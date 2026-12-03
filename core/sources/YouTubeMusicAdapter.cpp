#include "YouTubeMusicAdapter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <future>

namespace ump {
namespace {

using json = nlohmann::json;

// WEB_REMIX client identity (MetrolistGroup/innertubex models/YouTubeClient.kt). Bump clientVersion
// when YouTube rotates it (search/browse keep working for a long window regardless).
constexpr const char *kClientName    = "WEB_REMIX";
constexpr const char *kClientVersion = "1.20260707.12.00";
constexpr const char *kClientId      = "67";
constexpr const char *kUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:140.0) Gecko/20100101 Firefox/140.0";
constexpr const char *kApiBase = "https://music.youtube.com/youtubei/v1/";
constexpr const char *kOrigin  = "https://music.youtube.com";
constexpr const char *kReferer = "https://music.youtube.com/";

// --- tiny guarded JSON navigation (never throws) ------------------------------------------------
const json *obj(const json *n, const char *k) {
    if (n && n->is_object()) { auto it = n->find(k); if (it != n->end()) return &*it; }
    return nullptr;
}
const json *idx(const json *n, std::size_t i) {
    if (n && n->is_array() && i < n->size()) return &(*n)[i];
    return nullptr;
}
std::string str(const json *n) { return (n && n->is_string()) ? n->get<std::string>() : std::string(); }

// Concatenate a text node's runs (or its simpleText).
std::string runsText(const json *t) {
    if (!t || !t->is_object()) return {};
    if (const json *r = obj(t, "runs"); r && r->is_array()) {
        std::string out;
        for (const auto &run : *r) if (run.is_object()) if (auto it = run.find("text"); it != run.end() && it->is_string()) out += it->get<std::string>();
        return out;
    }
    return str(obj(t, "simpleText"));
}

// Largest thumbnail url anywhere under `node` (YouTube lists them smallest-first).
std::string bestThumb(const json *node) {
    std::string best;
    std::function<void(const json &)> go = [&](const json &x) {
        if (x.is_object()) {
            if (auto it = x.find("thumbnails"); it != x.end() && it->is_array())
                for (const auto &t : *it) if (t.is_object()) if (auto u = t.find("url"); u != t.end() && u->is_string()) best = u->get<std::string>();
            for (auto it = x.begin(); it != x.end(); ++it) go(it.value());
        } else if (x.is_array()) {
            for (const auto &v : x) go(v);
        }
    };
    if (node) go(*node);
    return best;
}

bool isTimeTok(const std::string &s) {
    if (s.empty()) return false;
    int colons = 0;
    for (char c : s) { if (c == ':') ++colons; else if (!std::isdigit(static_cast<unsigned char>(c))) return false; }
    return colons >= 1;
}
int parseTime(const std::string &s) {
    if (!isTimeTok(s)) return 0;
    int total = 0, cur = 0;
    for (char c : s) { if (c == ':') { total = total * 60 + cur; cur = 0; } else cur = cur * 10 + (c - '0'); }
    return total * 60 + cur;
}

// First object carrying `key` anywhere under `root` (DFS). Used for headers and shelves.
const json *findFirst(const json *root, const char *key) {
    if (!root) return nullptr;
    if (root->is_object()) {
        if (auto it = root->find(key); it != root->end()) return &it.value();
        for (auto it = root->begin(); it != root->end(); ++it) if (const json *r = findFirst(&it.value(), key)) return r;
    } else if (root->is_array()) {
        for (const auto &v : *root) if (const json *r = findFirst(&v, key)) return r;
    }
    return nullptr;
}

// musicResponsiveListItemRenderer helpers --------------------------------------------------------
const json *flexCol(const json &item, int col) {
    const json *c = idx(obj(&item, "flexColumns"), static_cast<std::size_t>(col));
    return c ? obj(c, "musicResponsiveListItemFlexColumnRenderer") : nullptr;
}
std::string flexText(const json &item, int col) { return runsText(obj(flexCol(item, col), "text")); }

std::string videoIdOf(const json &item) {
    if (std::string v = str(obj(obj(&item, "playlistItemData"), "videoId")); !v.empty()) return v;
    if (const json *ne = obj(&item, "navigationEndpoint"))
        if (std::string v = str(obj(obj(ne, "watchEndpoint"), "videoId")); !v.empty()) return v;
    // overlay play button
    if (const json *ov = obj(&item, "overlay"))
        if (std::string v = str(obj(obj(obj(obj(obj(obj(ov, "musicItemThumbnailOverlayRenderer"), "content"),
                                                   "musicPlayButtonRenderer"), "playNavigationEndpoint"),
                                           "watchEndpoint"), "videoId")); !v.empty()) return v;
    // first flex run's watchEndpoint
    if (const json *fc0 = flexCol(item, 0))
        if (const json *run0 = idx(obj(obj(fc0, "text"), "runs"), 0))
            if (std::string v = str(obj(obj(obj(run0, "navigationEndpoint"), "watchEndpoint"), "videoId")); !v.empty()) return v;
    return {};
}
std::string browseIdOf(const json &item) {
    return str(obj(obj(obj(&item, "navigationEndpoint"), "browseEndpoint"), "browseId"));
}
// Artist (first run) and embedded duration out of the "Artist · Album · 3:52" subtitle line.
void parseSubtitleLine(const json &item, int col, std::string &artist, int &durationSec) {
    const json *runs = obj(obj(flexCol(item, col), "text"), "runs");
    if (!runs || !runs->is_array()) return;
    for (std::size_t i = 0; i < runs->size(); ++i) {
        const std::string t = str(obj(&(*runs)[i], "text"));
        if (i == 0) artist = t;
        if (int d = parseTime(t); d > 0) durationSec = d;
    }
}

// The whole credit of a track row («Zara Larsson & Tyga» comes as three runs), up to the first " • "
// or time token — the part of the second column that names who sings it.
std::string creditOf(const json &item) {
    const json *runs = obj(obj(flexCol(item, 1), "text"), "runs");
    std::string out;
    if (!runs || !runs->is_array()) return out;
    for (const auto &run : *runs) {
        const std::string t = str(obj(&run, "text"));
        if (t == " \xE2\x80\xA2 " || isTimeTok(t)) break;
        out += t;
    }
    return out;
}

// The same credit out of any run list (a two-row card's subtitle: «Michael Jackson • 1.3B views»).
std::string creditOfRuns(const json *runs) {
    std::string out;
    if (!runs || !runs->is_array()) return out;
    for (const auto &run : *runs) {
        const std::string t = str(obj(&run, "text"));
        if (t == " \xE2\x80\xA2 " || isTimeTok(t)) break;
        out += t;
    }
    return out;
}

// Every object carrying `key` under `root`, in document order (not descending into a hit).
void collectAll(const json *root, const char *key, std::vector<const json *> &out) {
    if (!root) return;
    if (root->is_object()) {
        if (auto it = root->find(key); it != root->end()) { out.push_back(&it.value()); return; }
        for (auto it = root->begin(); it != root->end(); ++it) collectAll(&it.value(), key, out);
    } else if (root->is_array()) {
        for (const auto &v : *root) collectAll(&v, key, out);
    }
}

// A list row that is a control, not a track: the library's «Shuffle all» (a watchPlaylistEndpoint, no item
// data of its own).
bool isControlRow(const json &item) {
    return obj(obj(&item, "navigationEndpoint"), "watchPlaylistEndpoint") && !obj(&item, "playlistItemData");
}

YouTubeMusicAdapter::Track trackFromItem(const json &item, int number) {
    YouTubeMusicAdapter::Track tr;
    tr.number = number;
    tr.videoId = videoIdOf(item);
    tr.title = flexText(item, 0);
    parseSubtitleLine(item, 1, tr.artist, tr.durationSec);
    if (std::string credit = creditOf(item); !credit.empty()) tr.artist = std::move(credit);
    // Album and playlist rows keep the length in their fixed column ("4:36"), not in the subtitle.
    if (tr.durationSec == 0)
        if (const json *fx = idx(obj(&item, "fixedColumns"), 0))
            tr.durationSec = parseTime(runsText(obj(obj(fx, "musicResponsiveListItemFixedColumnRenderer"), "text")));
    tr.thumb = bestThumb(obj(&item, "thumbnail"));
    return tr;
}

// A library page (FEmusic_liked_videos, FEmusic_history): the rows of EVERY musicShelfRenderer on it — the
// history is one shelf a day or month — minus the «Shuffle all» control, a song once (its first, i.e.
// newest, row), numbered 1… in that order.
std::vector<YouTubeMusicAdapter::Track> libraryTracks(const json &doc) {
    std::vector<const json *> shelves;
    collectAll(&doc, "musicShelfRenderer", shelves);
    std::vector<YouTubeMusicAdapter::Track> out;
    std::vector<std::string> seen;
    for (const json *shelf : shelves) {
        const json *items = obj(shelf, "contents");
        if (!items || !items->is_array()) continue;
        for (const auto &it : *items) {
            const json *r = obj(&it, "musicResponsiveListItemRenderer");
            if (!r || isControlRow(*r)) continue;
            YouTubeMusicAdapter::Track t = trackFromItem(*r, static_cast<int>(out.size()) + 1);
            if (t.videoId.empty() || t.title.empty()) continue;
            if (std::find(seen.begin(), seen.end(), t.videoId) != seen.end()) continue;
            seen.push_back(t.videoId);
            out.push_back(std::move(t));
        }
    }
    return out;
}

// The play queue of a `next` answer — a radio / automix: playlistPanelVideoRenderer rows, some wrapped
// in playlistPanelVideoWrapperRenderer.primaryRenderer (a song with an audio/video twin). A song once.
std::vector<YouTubeMusicAdapter::Track> queueTracks(const json &doc) {
    std::vector<YouTubeMusicAdapter::Track> out;
    const json *items = obj(findFirst(&doc, "playlistPanelRenderer"), "contents");
    if (!items || !items->is_array()) return out;
    std::vector<std::string> seen;
    for (const auto &it : *items) {
        const json *v = obj(&it, "playlistPanelVideoRenderer");
        if (!v) v = obj(obj(obj(&it, "playlistPanelVideoWrapperRenderer"), "primaryRenderer"), "playlistPanelVideoRenderer");
        if (!v) continue;
        YouTubeMusicAdapter::Track t;
        t.videoId = str(obj(v, "videoId"));
        if (t.videoId.empty()) t.videoId = str(obj(obj(obj(v, "navigationEndpoint"), "watchEndpoint"), "videoId"));
        t.title = runsText(obj(v, "title"));
        if (t.videoId.empty() || t.title.empty()) continue;
        if (std::find(seen.begin(), seen.end(), t.videoId) != seen.end()) continue;
        t.artist = runsText(obj(v, "shortBylineText"));
        if (t.artist.empty()) t.artist = creditOfRuns(obj(obj(v, "longBylineText"), "runs"));
        t.durationSec = parseTime(runsText(obj(v, "lengthText")));
        t.thumb = bestThumb(obj(v, "thumbnail"));
        t.number = static_cast<int>(out.size()) + 1;
        seen.push_back(t.videoId);
        out.push_back(std::move(t));
    }
    return out;
}

// The continuation token of a section list (first page or a continuation of it); empty = the last page.
std::string nextContinuation(const json *sectionList) {
    return str(obj(obj(idx(obj(sectionList, "continuations"), 0), "nextContinuationData"), "continuation"));
}

// The home feed's shelves on one page into `out`: carousels of albums / playlists (cards) and of songs /
// music videos (tracks). Artists, moods and anything else that is no card and no song are left out, and a
// shelf with nothing left is dropped.
void appendHomeSections(const json *contents, std::vector<YouTubeMusicAdapter::HomeSection> &out) {
    if (!contents || !contents->is_array()) return;
    for (const auto &sec : *contents) {
        const json *car = obj(&sec, "musicCarouselShelfRenderer");
        if (!car) car = obj(&sec, "musicImmersiveCarouselShelfRenderer");
        const json *items = obj(car, "contents");
        if (!items || !items->is_array()) continue;
        YouTubeMusicAdapter::HomeSection hs;
        if (const json *hdr = obj(car, "header"); hdr && hdr->is_object())
            for (auto h = hdr->begin(); h != hdr->end() && hs.title.empty(); ++h)
                hs.title = runsText(obj(&h.value(), "title"));
        std::vector<std::string> seen;
        for (const auto &it : *items) {
            if (const json *tr = obj(&it, "musicTwoRowItemRenderer")) {
                const std::string title = runsText(obj(tr, "title"));
                if (title.empty()) continue;
                const std::string bid = browseIdOf(*tr);
                std::string prefix;
                if (bid.rfind("MPRE", 0) == 0) prefix = "ytm_album_";
                else if (bid.rfind("VL", 0) == 0) prefix = "ytm_pl_";
                if (!prefix.empty()) {
                    const std::string ref = prefix + bid;
                    if (std::find(seen.begin(), seen.end(), ref) != seen.end()) continue;
                    seen.push_back(ref);
                    SearchResult sr;
                    sr.rawTitle = title;
                    sr.sourceRef = ref;
                    sr.isBrowsable = true;
                    if (std::string sub = runsText(obj(tr, "subtitle")); !sub.empty()) sr.overview = sub;
                    if (std::string th = bestThumb(tr); !th.empty()) sr.posterUrl = th;
                    hs.cards.push_back(std::move(sr));
                    continue;
                }
                // A song or a music video: a watchEndpoint, no page of its own.
                const std::string vid = str(obj(obj(obj(tr, "navigationEndpoint"), "watchEndpoint"), "videoId"));
                if (vid.empty() || std::find(seen.begin(), seen.end(), vid) != seen.end()) continue;
                seen.push_back(vid);
                YouTubeMusicAdapter::Track t;
                t.number = static_cast<int>(hs.songs.size()) + 1;
                t.videoId = vid;
                t.title = title;
                t.artist = creditOfRuns(obj(obj(tr, "subtitle"), "runs"));
                t.thumb = bestThumb(obj(tr, "thumbnailRenderer"));
                hs.songs.push_back(std::move(t));
            } else if (const json *r = obj(&it, "musicResponsiveListItemRenderer")) {
                if (isControlRow(*r)) continue;
                YouTubeMusicAdapter::Track t = trackFromItem(*r, static_cast<int>(hs.songs.size()) + 1);
                if (t.videoId.empty() || t.title.empty()) continue;
                if (std::find(seen.begin(), seen.end(), t.videoId) != seen.end()) continue;
                seen.push_back(t.videoId);
                hs.songs.push_back(std::move(t));
            }
        }
        if (!hs.cards.empty() || !hs.songs.empty()) out.push_back(std::move(hs));
    }
}

} // namespace

const char *YouTubeMusicAdapter::kFilterSong     = "EgWKAQIIAWoKEAkQBRAKEAMQBA%3D%3D";
const char *YouTubeMusicAdapter::kFilterAlbum    = "EgWKAQIYAWoKEAkQChAFEAMQBA%3D%3D";
const char *YouTubeMusicAdapter::kFilterPlaylist = "EgeKAQQoAEABagoQAxAEEAoQCRAF";
const char *YouTubeMusicAdapter::kFilterArtist   = "EgWKAQIgAWoKEAkQChAFEAMQBA%3D%3D";
const char *YouTubeMusicAdapter::kFilterVideo    = "EgWKAQIQAWoKEAkQChAFEAMQBA%3D%3D";

const char *YouTubeMusicAdapter::kLikedRef   = "ytm_pl_FEmusic_liked_videos";
const char *YouTubeMusicAdapter::kHistoryRef = "ytm_pl_FEmusic_history";

YouTubeMusicAdapter::YouTubeMusicAdapter(IHttpClient &http, StreamResolver resolver, bool enabled,
                                         std::string gl, std::string hl)
    : http_(http), resolver_(std::move(resolver)), enabled_(enabled), gl_(std::move(gl)), hl_(std::move(hl)) {}

Result<std::string> YouTubeMusicAdapter::post(const std::string &endpoint, const std::string &extraJson, bool anonymous) {
    if (!enabled_) return SourceError::Unsupported;
    // {"context":{"client":{…}},<extra>} — extraJson is a leading fragment like "\"query\":\"x\"".
    std::string body = "{\"context\":{\"client\":{\"clientName\":\"" + std::string(kClientName) +
                       "\",\"clientVersion\":\"" + kClientVersion + "\",\"gl\":\"" + gl_ +
                       "\",\"hl\":\"" + hl_ + "\"}}";
    if (!extraJson.empty()) { body += ","; body += extraJson; }
    body += "}";

    HttpHeaders headers = {
        {"Content-Type", "application/json"},
        {"User-Agent", kUserAgent},
        {"X-Goog-Api-Format-Version", "1"},
        {"X-YouTube-Client-Name", kClientId},
        {"X-YouTube-Client-Version", kClientVersion},
        {"Origin", kOrigin},
        {"X-Origin", kOrigin},
        {"Referer", kReferer},
        {"Accept-Language", hl_ + "-" + gl_ + "," + hl_ + ";q=0.9"},
    };
    if (auth_ && !anonymous)   // signed in: Cookie + Authorization + X-Goog-AuthUser (an empty map = anonymous this time)
        for (auto &[k, v] : auth_()) headers[k] = std::move(v);
    const char *sep = endpoint.find('?') == std::string::npos ? "?" : "&";
    auto resp = http_.post(std::string(kApiBase) + endpoint + sep + "prettyPrint=false", body, "application/json", headers);
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<std::string> YouTubeMusicAdapter::rawSearch(const std::string &query, const std::string &params) {
    std::string extra = "\"query\":" + json(query).dump();
    if (!params.empty()) extra += ",\"params\":" + json(params).dump();
    return post("search", extra);
}
Result<std::string> YouTubeMusicAdapter::rawBrowse(const std::string &browseId) {
    return post("browse", "\"browseId\":" + json(browseId).dump());
}

namespace {
// The item list of the first musicShelfRenderer in a FILTERED search response (skips the leading
// itemSectionRenderer chips). Returns nullptr if none.
const json *searchShelfItems(const json &doc) {
    const json *sl = obj(obj(obj(idx(obj(obj(obj(&doc, "contents"), "tabbedSearchResultsRenderer"), "tabs"), 0),
                                 "tabRenderer"), "content"), "sectionListRenderer");
    const json *contents = obj(sl, "contents");
    if (contents && contents->is_array())
        for (const auto &sec : *contents)
            if (const json *ms = obj(&sec, "musicShelfRenderer"))
                if (const json *c = obj(ms, "contents"); c && c->is_array()) return c;
    return nullptr;
}
} // namespace

Result<std::vector<SearchResult>>
YouTubeMusicAdapter::search(const std::string &query, const SearchHints &) {
    if (query.empty()) return homeTitles(0);
    std::vector<SearchResult> out;

    // setParallelSearch: the album and playlist queries leave now and are read below. An early return
    // still waits for them (a std::async future blocks in its destructor), so the captures stay valid.
    std::future<Result<std::string>> albumsAhead, playlistsAhead;
    if (parallelSearch_) {
        albumsAhead = std::async(std::launch::async, [this, &query] { return rawSearch(query, kFilterAlbum); });
        playlistsAhead = std::async(std::launch::async, [this, &query] { return rawSearch(query, kFilterPlaylist); });
    }

    // Songs (playable leaves).
    if (auto body = rawSearch(query, kFilterSong)) {
        const json doc = json::parse(*body, nullptr, false);
        if (const json *items = searchShelfItems(doc))
            for (const auto &it : *items)
                if (const json *r = obj(&it, "musicResponsiveListItemRenderer")) {
                    const std::string vid = videoIdOf(*r), title = flexText(*r, 0);
                    if (vid.empty() || title.empty()) continue;
                    SearchResult sr;
                    sr.rawTitle = title;
                    sr.sourceRef = "ytm_song_" + vid;
                    sr.isPlayable = true;
                    std::string artist; int dur = 0; parseSubtitleLine(*r, 1, artist, dur);
                    if (!artist.empty()) sr.overview = artist;              // shown as the card subtitle
                    if (dur > 0) sr.runtimeMin = (dur + 59) / 60;
                    if (std::string th = bestThumb(obj(r, "thumbnail")); !th.empty()) sr.posterUrl = th;
                    out.push_back(std::move(sr));
                }
    } else if (body.error() != SourceError::NotFound) {
        return body.error();   // propagate a real transport error only if we got nothing at all
    }

    // Albums + playlists (browsable cards).
    struct Filt { const char *params; const char *prefix; };
    for (const Filt f : {Filt{kFilterAlbum, "ytm_album_"}, Filt{kFilterPlaylist, "ytm_pl_"}}) {
        std::future<Result<std::string>> &ahead = f.params == kFilterAlbum ? albumsAhead : playlistsAhead;
        auto body = ahead.valid() ? ahead.get() : rawSearch(query, f.params);
        if (!body) continue;
        const json doc = json::parse(*body, nullptr, false);
        const json *items = searchShelfItems(doc);
        if (!items) continue;
        for (const auto &it : *items)
            if (const json *r = obj(&it, "musicResponsiveListItemRenderer")) {
                const std::string bid = browseIdOf(*r), title = flexText(*r, 0);
                if (bid.empty() || title.empty()) continue;
                SearchResult sr;
                sr.rawTitle = title;
                sr.sourceRef = std::string(f.prefix) + bid;
                sr.isBrowsable = true;
                std::string artist; int dur = 0; parseSubtitleLine(*r, 1, artist, dur);
                if (!artist.empty()) sr.overview = artist;
                if (std::string th = bestThumb(obj(r, "thumbnail")); !th.empty()) sr.posterUrl = th;
                out.push_back(std::move(sr));
            }
    }
    return out;
}

namespace {
// Lower case for matching words: ASCII and Russian (UTF-8 А–Я, Ё), with ё read as е. Other bytes as they are.
std::string foldCase(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const unsigned char n = i + 1 < s.size() ? static_cast<unsigned char>(s[i + 1]) : 0;
        if (c < 0x80) { out += static_cast<char>(std::tolower(c)); continue; }
        if (c == 0xD0 && n >= 0x90 && n <= 0x9F) { out += '\xD0'; out += static_cast<char>(n + 0x20); ++i; continue; } // А–П
        if (c == 0xD0 && n >= 0xA0 && n <= 0xAF) { out += '\xD1'; out += static_cast<char>(n - 0x20); ++i; continue; } // Р–Я
        if ((c == 0xD0 && n == 0x81) || (c == 0xD1 && n == 0x91)) { out += "\xD0\xB5"; ++i; continue; }               // Ё ё → е
        out += static_cast<char>(c);
    }
    return out;
}
// The words of a query, folded: split on ASCII that is not a letter or digit («AC/DC» → ac, dc; «Би-2» → би, 2).
std::vector<std::string> queryWords(const std::string &query) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : foldCase(query)) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x80 && !std::isalnum(c)) { if (!cur.empty()) out.push_back(std::move(cur)); cur.clear(); }
        else cur += ch;
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}
} // namespace

Result<std::vector<SearchResult>> YouTubeMusicAdapter::searchVideos(const std::string &query) {
    if (query.empty()) return SourceError::NotFound;
    // Anonymous on purpose: signed in, YouTube personalises this list, and on 19.10 «AC/DC» put Thunderstruck
    // fifth and «Кино Группа крови» left the song itself out of the top three.
    std::string extra = "\"query\":" + json(query).dump() + ",\"params\":" + json(kFilterVideo).dump();
    auto body = post("search", extra, /*anonymous=*/true);
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    const std::vector<std::string> words = queryWords(query);
    struct Hit { SearchResult sr; int rank; };
    std::vector<Hit> hits;
    if (const json *items = searchShelfItems(doc))
        for (const auto &it : *items)
            if (const json *r = obj(&it, "musicResponsiveListItemRenderer")) {
                const std::string vid = videoIdOf(*r), title = flexText(*r, 0);
                if (vid.empty() || title.empty()) continue;
                SearchResult sr;
                sr.rawTitle = title;
                sr.sourceRef = "ytv_" + vid;
                sr.isPlayable = true;
                // «AC/DC • 1.7B views • 4:53»: the credit is the part before the first " • ".
                std::string artist; int dur = 0; parseSubtitleLine(*r, 1, artist, dur);
                if (std::string credit = creditOf(*r); !credit.empty()) artist = std::move(credit);
                if (!artist.empty()) sr.overview = artist;
                if (dur > 0) sr.runtimeMin = (dur + 59) / 60;
                if (std::string th = bestThumb(obj(r, "thumbnail")); !th.empty()) sr.posterUrl = th;
                // A clip's length: not a «Greatest Hits» compilation of an hour and more (YouTube's own
                // first hit for a bare artist), not a Short or a teaser; an unknown length is suspect too.
                const bool fits = dur >= kClipMinSec && dur <= kClipMaxSec;
                // The type sits in the play button's watchEndpoint: OMV is the official video. It wins only
                // when it carries every word of the query: «Кино Группа крови» must not become the band's
                // official «Звезда по имени Солнце» over the song itself, uploaded by a fan.
                const bool official = str(findFirst(r, "musicVideoType")) == "MUSIC_VIDEO_TYPE_OMV";
                const std::string hay = foldCase(title + " " + artist);
                const bool allWords = std::all_of(words.begin(), words.end(),
                                                  [&](const std::string &w) { return hay.find(w) != std::string::npos; });
                hits.push_back({std::move(sr), (fits ? 0 : 2) + (official && allWords ? 0 : 1)});
            }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.rank < b.rank; });
    std::vector<SearchResult> out;
    for (auto &h : hits) out.push_back(std::move(h.sr));
    return out;
}

Result<std::vector<YouTubeMusicAdapter::Track>> YouTubeMusicAdapter::clipRadio(const std::string &videoId) {
    if (videoId.empty()) return SourceError::NotFound;
    const std::string key = "clipradio:" + videoId;
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch()).count();
    if (tracksTtlMs_ > 0) {
        std::lock_guard<std::mutex> lk(tracksMu_);
        if (auto it = tracksCache_.find(key); it != tracksCache_.end() && now - it->second.atMs < tracksTtlMs_)
            return it->second.tracks;
    }
    const std::string extra = "\"playlistId\":" + json("RDAMVM" + videoId).dump() + ",\"videoId\":" + json(videoId).dump()
                              + ",\"isAudioOnly\":false";
    auto body = post("next", extra, /*anonymous=*/true);
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    const json *items = obj(findFirst(&doc, "playlistPanelRenderer"), "contents");
    if (!items || !items->is_array()) return SourceError::NotFound;
    const auto has = [](const std::string &hay, std::initializer_list<const char *> words) {
        return std::any_of(words.begin(), words.end(), [&](const char *w) { return hay.find(w) != std::string::npos; });
    };
    std::vector<Track> official, fan;
    std::vector<std::string> seen{videoId};
    for (const auto &it : *items) {
        // A row, or a song with its video twin: of these, the one that is a video.
        std::vector<const json *> cands;
        if (const json *v = obj(&it, "playlistPanelVideoRenderer")) cands.push_back(v);
        if (const json *w = obj(&it, "playlistPanelVideoWrapperRenderer")) {
            if (const json *p = obj(obj(w, "primaryRenderer"), "playlistPanelVideoRenderer")) cands.push_back(p);
            if (const json *cs = obj(w, "counterpart"); cs && cs->is_array())
                for (const auto &c : *cs)
                    if (const json *v = obj(obj(&c, "counterpartRenderer"), "playlistPanelVideoRenderer")) cands.push_back(v);
        }
        for (const json *v : cands) {
            const std::string type = str(findFirst(obj(v, "navigationEndpoint"), "musicVideoType"));
            const bool omv = type == "MUSIC_VIDEO_TYPE_OMV";
            if (!omv && type != "MUSIC_VIDEO_TYPE_UGC") continue;   // ATV: a song, a still cover
            Track t;
            t.videoId = str(obj(v, "videoId"));
            if (t.videoId.empty()) t.videoId = str(obj(obj(obj(v, "navigationEndpoint"), "watchEndpoint"), "videoId"));
            t.title = runsText(obj(v, "title"));
            if (t.videoId.empty() || t.title.empty()) continue;
            if (std::find(seen.begin(), seen.end(), t.videoId) != seen.end()) continue;
            t.durationSec = parseTime(runsText(obj(v, "lengthText")));
            if (t.durationSec < kClipMinSec || t.durationSec > kClipMaxSec) continue;
            const std::string low = foldCase(t.title);
            if (has(low, {"official audio", "(audio)", "[audio]", "audio only", "lyric", "visualizer", "visualiser",
                          "текст песни", "караоке", "karaoke"})) continue;
            if (!omv && !has(low, {"клип", "official video", "official music video", "music video", "official hd video",
                                   "official 4k video"})) continue;
            t.artist = creditOfRuns(obj(obj(v, "longBylineText"), "runs"));
            if (t.artist.empty()) t.artist = runsText(obj(v, "shortBylineText"));
            t.thumb = bestThumb(obj(v, "thumbnail"));
            seen.push_back(t.videoId);
            (omv ? official : fan).push_back(std::move(t));
            break;
        }
    }
    std::vector<Track> out = std::move(official);
    for (auto &t : fan) out.push_back(std::move(t));
    for (std::size_t i = 0; i < out.size(); ++i) out[i].number = static_cast<int>(i) + 1;
    if (out.empty()) return SourceError::NotFound;
    if (tracksTtlMs_ > 0) {
        std::lock_guard<std::mutex> lk(tracksMu_);
        if (tracksCache_.size() >= 256) tracksCache_.clear();
        tracksCache_[key] = {now, out};
    }
    return out;
}

Result<std::vector<SearchResult>> YouTubeMusicAdapter::homeTitles(int limit) {
    auto body = rawBrowse("FEmusic_home");
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    std::vector<SearchResult> out;
    std::vector<std::string> seen;

    const json *sl = obj(obj(obj(idx(obj(obj(obj(&doc, "contents"), "singleColumnBrowseResultsRenderer"),
                                           "tabs"), 0), "tabRenderer"), "content"), "sectionListRenderer");
    const json *sections = obj(sl, "contents");
    if (!sections || !sections->is_array()) return out;

    const std::size_t cap = limit > 0 ? static_cast<std::size_t>(limit) : 60;
    for (const auto &sec : *sections) {
        const json *car = obj(&sec, "musicCarouselShelfRenderer");
        const json *items = obj(car, "contents");
        if (!items || !items->is_array()) continue;
        for (const auto &it : *items) {
            const json *tr = obj(&it, "musicTwoRowItemRenderer");
            if (!tr) continue;
            const std::string bid = browseIdOf(*tr);
            std::string prefix;
            if (bid.rfind("MPRE", 0) == 0) prefix = "ytm_album_";
            else if (bid.rfind("VL", 0) == 0) prefix = "ytm_pl_";
            else continue;                              // artists/moods/etc. — not a playable card
            const std::string ref = prefix + bid;
            if (std::find(seen.begin(), seen.end(), ref) != seen.end()) continue;
            const std::string title = runsText(obj(tr, "title"));
            if (title.empty()) continue;
            SearchResult sr;
            sr.rawTitle = title;
            sr.sourceRef = ref;
            sr.isBrowsable = true;
            if (std::string sub = runsText(obj(tr, "subtitle")); !sub.empty()) sr.overview = sub;
            if (std::string th = bestThumb(tr); !th.empty()) sr.posterUrl = th;
            out.push_back(std::move(sr));
            seen.push_back(ref);
            if (out.size() >= cap) return out;
        }
    }
    return out;
}

Result<std::vector<SearchResult>> YouTubeMusicAdapter::libraryPlaylists(int limit) {
    return gridCards("FEmusic_liked_playlists", limit);
}
Result<std::vector<SearchResult>> YouTubeMusicAdapter::mixedForYou(int limit) {
    return gridCards("FEmusic_mixed_for_you", limit);
}

Result<std::vector<SearchResult>> YouTubeMusicAdapter::gridCards(const std::string &browseId, int limit) {
    if (!signedIn()) return SourceError::Unsupported;
    auto body = rawBrowse(browseId);
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    std::vector<const json *> cells;
    collectAll(&doc, "musicTwoRowItemRenderer", cells);
    const std::size_t cap = limit > 0 ? static_cast<std::size_t>(limit) : 60;
    std::vector<SearchResult> out;
    for (const json *tr : cells) {
        // «New playlist» is a createPlaylistEndpoint with no page; anything else without one is no card.
        const std::string bid = browseIdOf(*tr);
        std::string prefix;
        if (bid.rfind("VL", 0) == 0) prefix = "ytm_pl_";
        else if (bid.rfind("MPRE", 0) == 0) prefix = "ytm_album_";
        else continue;
        const std::string title = runsText(obj(tr, "title"));
        if (title.empty()) continue;
        const std::string ref = prefix + bid;
        if (std::any_of(out.begin(), out.end(), [&](const SearchResult &s) { return s.sourceRef == ref; })) continue;
        SearchResult sr;
        sr.rawTitle = title;
        sr.sourceRef = ref;
        sr.isBrowsable = true;
        if (std::string sub = runsText(obj(tr, "subtitle")); !sub.empty()) sr.overview = sub;
        if (std::string th = bestThumb(tr); !th.empty()) sr.posterUrl = th;
        out.push_back(std::move(sr));
        if (out.size() >= cap) break;
    }
    return out;
}

Result<std::vector<YouTubeMusicAdapter::HomeSection>> YouTubeMusicAdapter::homeSections(int maxPages) {
    auto body = rawBrowse("FEmusic_home");
    if (!body) return body.error();
    std::vector<HomeSection> out;
    std::string token;
    {
        const json doc = json::parse(*body, nullptr, false);
        const json *sl = obj(obj(obj(idx(obj(obj(obj(&doc, "contents"), "singleColumnBrowseResultsRenderer"),
                                               "tabs"), 0), "tabRenderer"), "content"), "sectionListRenderer");
        appendHomeSections(obj(sl, "contents"), out);
        token = nextContinuation(sl);
    }
    // The site loads the rest of the feed as the page scrolls: browse?ctoken=…&continuation=…&type=next.
    // A page that fails ends the walk — what came before is still a feed.
    for (int page = 0; page < maxPages && !token.empty(); ++page) {
        auto more = post("browse?ctoken=" + token + "&continuation=" + token + "&type=next", std::string());
        if (!more) break;
        const json doc = json::parse(*more, nullptr, false);
        const json *slc = obj(obj(&doc, "continuationContents"), "sectionListContinuation");
        appendHomeSections(obj(slc, "contents"), out);
        token = nextContinuation(slc);
    }
    return out;
}

Result<std::vector<YouTubeMusicAdapter::Track>> YouTubeMusicAdapter::tracks(const std::string &cardRef) {
    if (cardRef.rfind("ytm_song_", 0) == 0) {
        Track t; t.number = 1; t.videoId = cardRef.substr(std::string("ytm_song_").size());
        if (t.videoId.empty()) return SourceError::NotFound;
        return std::vector<Track>{t};
    }
    std::string browseId;
    if (cardRef.rfind("ytm_album_", 0) == 0) browseId = cardRef.substr(std::string("ytm_album_").size());
    else if (cardRef.rfind("ytm_pl_", 0) == 0) browseId = cardRef.substr(std::string("ytm_pl_").size());
    else return SourceError::NotFound;
    if (browseId.empty()) return SourceError::NotFound;
    // A list the gateway made (gatewayListRef): YouTube has no page for it, only its published copy knows it.
    if (browseId.rfind("UMP_", 0) == 0) return SourceError::NotFound;
    // The account's own pages answer only a signed-in request; without one, ask nothing.
    const bool library = browseId.rfind("FEmusic_", 0) == 0;
    if (library && !signedIn()) return SourceError::Unsupported;

    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch()).count();
    if (tracksTtlMs_ > 0) {
        std::lock_guard<std::mutex> lk(tracksMu_);
        if (auto it = tracksCache_.find(browseId); it != tracksCache_.end() && now - it->second.atMs < tracksTtlMs_)
            return it->second.tracks;
    }

    std::vector<Track> out;
    if (browseId.rfind("RD", 0) == 0) {
        // A radio / automix ("RDAMVM<videoId>": a song's radio): its tracks are the site's play queue, the
        // `next` endpoint — a browse of it has no track shelf.
        std::string extra = "\"playlistId\":" + json(browseId).dump() + ",\"isAudioOnly\":true";
        if (browseId.rfind("RDAMVM", 0) == 0 && browseId.size() > 6)
            extra += ",\"videoId\":" + json(browseId.substr(6)).dump();
        auto body = post("next", extra);
        if (!body) return body.error();
        out = queueTracks(json::parse(*body, nullptr, false));
    } else {
        auto body = rawBrowse(browseId);
        if (!body) return body.error();
        const json doc = json::parse(*body, nullptr, false);
        if (library) {
            out = libraryTracks(doc);
        } else {
            // Prefer the track shelf inside secondaryContents (the real list; avoids "related"/"other versions").
            const json *scope = obj(obj(obj(&doc, "contents"), "twoColumnBrowseResultsRenderer"), "secondaryContents");
            const json *shelf = findFirst(scope, "musicPlaylistShelfRenderer");
            if (!shelf) shelf = findFirst(scope, "musicShelfRenderer");
            if (!shelf) shelf = findFirst(&doc, "musicPlaylistShelfRenderer");
            if (!shelf) shelf = findFirst(&doc, "musicShelfRenderer");
            const json *items = obj(shelf, "contents");
            if (items && items->is_array()) {
                int n = 0;
                for (const auto &it : *items)
                    if (const json *r = obj(&it, "musicResponsiveListItemRenderer")) {
                        if (isControlRow(*r)) continue;
                        Track t = trackFromItem(*r, ++n);
                        if (t.videoId.empty() || t.title.empty()) { --n; continue; }
                        out.push_back(std::move(t));
                    }
            }
        }
    }
    if (out.empty()) return SourceError::NotFound;
    if (tracksTtlMs_ > 0) {   // only a real list is kept: a failed browse is asked again next time
        std::lock_guard<std::mutex> lk(tracksMu_);
        if (tracksCache_.size() >= 256)
            for (auto it = tracksCache_.begin(); it != tracksCache_.end();)
                it = (now - it->second.atMs >= tracksTtlMs_) ? tracksCache_.erase(it) : std::next(it);
        if (tracksCache_.size() >= 256) tracksCache_.clear();
        tracksCache_[browseId] = CachedTracks{now, out};
    }
    return out;
}

Result<std::vector<MediaOffer>>
YouTubeMusicAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    if (canonicalId.rfind("ytv_", 0) == 0) {   // a music video (searchVideos): one picture, whatever s/e
        const std::string videoId = canonicalId.substr(4);
        if (videoId.empty()) return SourceError::NotFound;
        MediaOffer o;
        o.id = "ytmusic:clip:" + videoId;
        o.adapterId = id();
        o.canonicalId = canonicalId;
        o.season = season;
        o.episode = episode;
        o.quality = "1080p";
        o.container = "mp4";
        o.streamRef = clipStreamRef(videoId);
        o.sourceRef = canonicalId;
        return std::vector<MediaOffer>{o};
    }
    if (canonicalId.rfind("ytm_", 0) != 0) return SourceError::Unsupported;   // not ours
    const int wantE = episode.value_or(1);
    std::string videoId = pin_ ? pin_(canonicalId, wantE) : std::string();   // the published list first
    if (videoId.empty()) {
        auto ts = tracks(canonicalId);
        if (!ts) return ts.error();
        if (ts->empty()) return SourceError::NotFound;
        const Track *chosen = nullptr;
        for (const auto &t : *ts) if (t.number == wantE) { chosen = &t; break; }
        if (!chosen && wantE >= 1 && static_cast<std::size_t>(wantE) <= ts->size()) chosen = &(*ts)[wantE - 1];
        if (!chosen) return SourceError::NotFound;
        videoId = chosen->videoId;
    }

    MediaOffer o;
    o.id = "ytmusic:" + videoId;
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "audio";
    o.container = "webm";                 // bestaudio is typically opus/webm; the player probes anyway
    o.streamRef = videoId;                // resolveStream() turns this into a fresh CDN URL (yt-dlp)
    o.sourceRef = canonicalId;
    return std::vector<MediaOffer>{o};
}

Result<ResolvedStream> YouTubeMusicAdapter::resolveStream(const MediaOffer &offer) {
    const std::string videoId = !offer.streamRef.empty() ? offer.streamRef : offer.id;
    if (videoId.empty()) return SourceError::NotFound;
    if (!resolver_) return SourceError::Unsupported;   // gateway didn't wire yt-dlp
    return resolver_(videoId);
}

} // namespace ump
