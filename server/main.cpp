// UmediaPlus headless PC-gateway server.
//
// A small cpp-httplib HTTP server exposing the Qt-independent ump_core
// (Catalog + ProgressStore) as a JSON API over localhost. The Qt/QML client
// and the web mock both talk to this gateway. No Qt headers here: this links
// only against ump_core and is built from the repo-root CMakeLists.
//
// Every response carries "Access-Control-Allow-Origin: *" and is sent as
// application/json so the browser mock can hit it cross-origin during dev.

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "domain.h"
#include "Catalog.h"
#include "CatalogTree.h"
#include "AtomicFile.h"
#include "ProgressStore.h"
#include "ports/SourceAdapter.h"
#include "SourceRegistry.h"
#include "DemoAdapter.h"
#include "sources/UmediaAdapter.h"
#include "sources/TorrServerAdapter.h"
#include "sources/JellyfinAdapter.h"
#include "sources/PlexAdapter.h"
#include "sources/DlnaClient.h"
#include "sources/SubsonicAdapter.h"
#include "sources/XtreamAdapter.h"
#include "sources/WebDavAdapter.h"
#include "sources/AudiobookshelfAdapter.h"
#include "sources/YouTubeMusicAdapter.h"
#include "sources/M3uPlaylist.h"
#include "Imdb.h"
#include "LocalMedia.h"
#include "LocalNfo.h"
#include "CatalogOps.h"
#include "DotEnv.h"
#include "AviProbe.h"
#include "Tmdb.h"
#include "OpenSubtitles.h"
#include "MusicLibrary.h"
#include "Podcasts.h"
#include "sources/TraktClient.h"
#include "HttplibHttpClient.h"
#include "UmediaHttpCache.h"
#include "Downloads.h"
#include "Credits.h"
#include "HomeFeed.h"
#include "CatalogWire.h"
#include "CatalogFacts.h"
#include "JsonFile.h"
#include "FileServe.h"
#include <regex>
#include "HddKeepWarm.h"
#include "MediaDirectory.h"
#include "LocalInventory.h"
#include "MediaSamples.h"
#include "ImdbSeriesIndex.h"
#include "YtMusicShelf.h"
#include "Intro.h"
#include "Prepare.h"
#include "Subprocess.h"
#include "YtDlp.h"
#include "YtDlpFast.h"
#include "PublicServices.h"
#include "CurlHttpClient.h"
#include "YtCookieAuth.h"
#include "YouTube.h"
#include "YouTubeHistory.h"
#include "EpisodeMeta.h"
#include "CachePolicy.h"
#include "ProgressSync.h"
#include "ViewerLibrary.h"
#include "RemoteDevices.h"
#include "ViewerHistory.h"
#include "ViewerProfiles.h"
#include "HouseholdBackup.h"
#include "ump_build_identity.h"
#include "Wanted.h"
#include "UmediaMatch.h"
#include "Weather.h"
#include "Lyrics.h"
#include "Recognize.h"
#include "AgeRatings.h"
#include "RecMetaStore.h"
#include "Recommendations.h"
#include "KidsAsk.h"
#include "KidsPlayback.h"
#include "KidsList.h"
#include "KidsMedia.h"
#include "KidsTime.h"


#include <optional>
#include <deque>
#include <string>
#include <vector>
#include <list>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <chrono>
#include <future>
#include <csignal>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <iostream>
#include <fstream>
#include <sstream>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <set>
#include <functional>
#include <tuple>
#include <cstdlib>
#include <cctype>
#include <filesystem>
#include <ctime>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

using json = nlohmann::json;

// All gateway-persistent storage lives under these two roots, in ONE place so a single env var can
// move everything (caches, offline downloads, watch state) off the system drive onto another disk.
//   UMP_DATA_DIR  — when set, BOTH roots point here (the whole footprint moves together).
//   default       — historical layout preserved: caches under %LOCALAPPDATA%/UmediaPlus, the small
//                   server_*.json state files in the process CWD (so existing installs don't orphan data).
inline std::filesystem::path gwCacheRoot() {
    if (const char *d = std::getenv("UMP_DATA_DIR"); d && *d) return std::filesystem::path(d);
    if (const char *la = std::getenv("LOCALAPPDATA"); la && *la) return std::filesystem::path(la) / "UmediaPlus";
    return std::filesystem::path("UmediaPlus");
}
inline std::filesystem::path gwStateRoot() {
    if (const char *d = std::getenv("UMP_DATA_DIR"); d && *d) return std::filesystem::path(d);
    return std::filesystem::path(".");
}

namespace {

// Per-season episode cap shared by every code path that flattens a umedia episode listing into
// JSON (buildUmediaCatalog's serials crawl, IMDb-chart resolveSeries, and /api/umedia/series).
// Long flat-listed shows (no season split on umedia, e.g. Columbo with 69 episodes) were silently
// truncated when this used to be a magic "60" copy-pasted at each site — bump generously and keep
// it in one place so the three sites can't drift apart again.
constexpr int kMaxEpisodesPerSeason = 500;

// ---- ump struct -> json converters -----------------------------------------
// Hand-written so core/ stays free of nlohmann (and Qt). Field names mirror the
// domain model in core/domain.h, which is what the client consumes — note this
// is intentionally NOT the raw catalog.json shape (e.g. continue rows expose
// the ContinueItem fields, not the file's curT/totT).

json toJson(const ump::Title &t) {
    return json{
        {"id", t.id},
        {"title", t.title},
        {"type", t.type},
        {"runtime", t.runtime}, {"runtimeMin", t.runtimeMin}, {"mediaKind", t.mediaKind},
        {"age", t.age},
        {"desc", t.desc},
        {"source", t.source},
        {"dub", t.dub},
        {"genres", t.genres},
        {"year", t.year},
        {"seasons", t.seasons},
        {"tmdb", t.tmdb},
        {"imdb", t.imdb},
        {"g0", t.g0},
        {"g1", t.g1},
        {"ga", t.ga},
    };
}

json toJson(const ump::Episode &e) {
    return json{
        {"n", e.n},
        {"title", e.title},
        {"dur", e.dur},
        {"watched", e.watched},
        {"current", e.current},
        {"progress", e.progress},
        {"ga", e.ga},
    };
}

json toJson(const ump::Dub &d) {
    return json{
        {"id", d.id},
        {"name", d.name},
        {"note", d.note},
        {"source", d.source},
        {"other", d.other},
    };
}

json toJson(const ump::ContinueItem &c) {
    return json{
        {"id", c.id},
        {"s", c.s},
        {"e", c.e},
        {"ep", c.ep},
        {"progress", c.progress},
        {"left", c.left},
        {"title", c.title},
        {"g0", c.g0},
        {"g1", c.g1},
        {"ga", c.ga},
    };
}

json toJson(const ump::HomeRow &r) {
    return json{
        {"key", r.key},
        {"title", r.title},
        {"items", r.items},
    };
}

json toJson(const ump::ProgressEntry &p) {
    return json{
        {"id", p.id},
        {"s", p.s},
        {"e", p.e},
        {"dub", p.dub},
        {"profile", p.profile},
        {"positionMs", p.positionMs},
        {"durationMs", p.durationMs},
        {"progress", p.progress},
        {"seq", p.seq},
    };
}

json toJson(const ump::SearchResult &r) {
    json j{
        {"title", r.rawTitle},
        {"ref", r.sourceRef},
        {"playable", r.isPlayable},
        {"browsable", r.isBrowsable},
    };
    if (r.year)       j["year"] = *r.year;
    if (r.posterUrl)  j["poster"] = *r.posterUrl;
    if (r.origTitle)  j["origTitle"] = *r.origTitle;
    if (r.country)    j["country"] = *r.country;
    if (r.genresCsv)  j["genres"] = *r.genresCsv;
    if (r.runtimeMin) j["runtime"] = *r.runtimeMin;
    return j;
}

json toJson(const ump::AudioTrack &a) {
    json j{
        // New doc-12 fields…
        {"id", a.id}, {"lang", a.lang}, {"studio", a.studio}, {"external", a.external},
        // …plus the legacy shape the current Qt client consumes (name/source/url/other).
        {"name", a.studio}, {"source", a.studio},
        {"url", a.audioUrl.value_or(std::string())}, {"other", a.external},
    };
    if (a.trackIndex) j["trackIndex"] = *a.trackIndex;
    return j;
}

template <typename T>
json toJsonArray(const std::vector<T> &v) {
    json arr = json::array();
    for (const auto &item : v)
        arr.push_back(toJson(item));
    return arr;
}

// ---- response helpers -------------------------------------------------------

// CORS allow-origin (#44): set from UMP_CORS_ORIGIN at startup. Default EMPTY → we emit NO
// Access-Control-Allow-Origin header, so a browser on another origin can't script the gateway. The Qt
// client (QNetworkAccessManager, not CORS-bound) and the same-origin /remote,/app pages are unaffected.
std::string g_corsOrigin;
void applyCors(httplib::Response &res) {
    if (!g_corsOrigin.empty()) res.set_header("Access-Control-Allow-Origin", g_corsOrigin);
}

// --- CSRF (#same-origin gate) --------------------------------------------------------------------
// The gateway listens on the LAN with no browser-facing authentication, and every POST handler parses
// the body as JSON regardless of Content-Type. That combination is exploitable from any page the user
// happens to have open: an HTML form with enctype="text/plain" posts a JSON-looking body cross-site,
// no preflight involved, and e.g. POST /api/profiles clears isKids/maxAge. Nothing today notices —
// what has kept it theoretical is only that g_corsOrigin defaults to empty, so the attacker cannot
// READ the response. Writing blind is enough for this endpoint.
//
// The rule below is deliberately "reject a MISMATCH", not "require a match": browsers attach Origin to
// every cross-site POST (form submissions included), while the native callers here — the Qt client,
// the TV, curl, the integration tests — send no Origin at all and must keep working. The web remote
// served by this same gateway posts same-origin, so its Origin equals Host and it passes.

// scheme://host:port -> "host:port", lowercased. Empty when the value is absent or unparseable.
std::string originHostPort(const std::string &v) {
    if (v.empty()) return {};
    const auto schemeEnd = v.find("://");
    const size_t b = (schemeEnd == std::string::npos) ? 0 : schemeEnd + 3;
    const auto e = v.find_first_of("/?#", b);
    std::string hp = (e == std::string::npos) ? v.substr(b) : v.substr(b, e - b);
    for (char &c : hp) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return hp;
}

// True when this request may mutate state. Uses Origin, falling back to Referer for the rare client
// that omits the former.
bool crossSiteRequest(const httplib::Request &req) {
    std::string origin = req.get_header_value("Origin");
    // "null" is what a sandboxed iframe or a file:// page sends. That is never one of our own pages,
    // so treat it as a mismatch rather than as "no Origin".
    if (origin.empty()) origin = req.get_header_value("Referer");
    if (origin.empty()) return false;                  // native client / curl / tests — not a browser
    if (origin == "null") return true;
    const std::string src = originHostPort(origin);
    if (src.empty()) return true;
    // An explicitly configured CORS origin is, by definition, a site we trust to script us.
    if (!g_corsOrigin.empty() && originHostPort(g_corsOrigin) == src) return false;

    const std::string rawHost = req.get_header_value("Host");
    if (rawHost.empty()) return true;                     // no Host to compare against
    // Normalise the Host header THROUGH THE SAME FUNCTION. Comparing it raw was wrong whenever the
    // port is implicit: a page served on :80 sends `Origin: http://h` and `Host: h`, which normalise
    // to "h:80" and "h" — a mismatch, and the web remote would have been refused on its own server.
    // Not reachable on the default :8770 (both sides carry the port), which is exactly why it would
    // have sat here unnoticed until someone moved the port or put a proxy in front.
    const std::string dst = originHostPort("http://" + rawHost);
    if (src == dst) return false;
    // Last allowance: TLS terminated in front of us. Then Origin is https (→ :443) while we see plain
    // http (→ :80) and the ports can never agree; fall back to comparing hostnames alone. Only when
    // BOTH sides left the port implicit — an explicit, differing port stays a mismatch.
    const bool srcImplicit = origin.find(':', origin.find("://") + 3) == std::string::npos;
    const bool dstImplicit = rawHost.find(':') == std::string::npos;
    if (srcImplicit && dstImplicit) {
        // Both sides are already "host:port"; drop the port we just filled in. rfind is right even
        // for an IPv6 literal, whose colons are inside the brackets that close before this one.
        const auto bare = [](const std::string &hp) { return hp.substr(0, hp.rfind(':')); };
        return bare(src) != bare(dst);
    }
    return true;
}

// Graceful shutdown (#42): SIGINT/SIGTERM stop the listen loop so main()'s post-listen join/drain runs
// (cached rebuild + downloads finish cleanly) instead of a hard mid-write kill.
httplib::Server *g_server = nullptr;
// Lets long-sleeping background loops (the series-index crawl retries) bail out promptly at
// shutdown instead of holding the final join for the rest of their back-off sleep.
std::atomic<bool> g_shuttingDown{false};
// Wakes the held long-polls (/api/remote/poll &wait=) so a stop does not wait them out. Set once before
// listen(). On Windows the CRT runs SIGINT/SIGTERM handlers on a thread of their own, not inside an
// interrupted one, so taking the poll's mutex here is safe.
std::function<void()> g_wakeLongPolls;
void onSignal(int) {
    g_shuttingDown.store(true);
    if (g_server) g_server->stop();
    if (g_wakeLongPolls) g_wakeLongPolls();
}

// UMP_MEM_TRACE=1: the process's private bytes after each start-up stage ("mem: <stage> N MB") — what the
// memory work of 03.11.2026 measured with; silent otherwise.
void memMark(const char *stage) {
#ifdef _WIN32
    static const bool on = [] { const char *v = std::getenv("UMP_MEM_TRACE"); return v && std::string(v) == "1"; }();
    if (!on) return;
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof c;
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&c), sizeof c))
        std::cout << "mem: " << stage << " " << (c.PrivateUsage >> 20) << " MB private, "
                  << (c.WorkingSetSize >> 20) << " MB working set" << std::endl;
#else
    (void)stage;
#endif
}

void sendJson(httplib::Response &res, const json &j, int status = 200) {
    res.status = status;
    applyCors(res);
    res.set_content(j.dump(), "application/json");
}

void sendError(httplib::Response &res, const std::string &msg, int status) {
    sendJson(res, json{{"error", msg}}, status);
}

// lookupNorm (the fuzzy-match normalizer of every series index here), umediaCatKey/sameUmediaRef
// (a umedia listing's stable identity) and isTconst live in server/EpisodeMeta.h now, shared with the
// tconst resolver and the episode-metadata store (and unit-tested there).
using umpgw::lookupNorm;
using umpgw::umediaCatKey;
using umpgw::sameUmediaRef;

// Which sources are worth converting at all (only the provider's old .avi rips — the reasoning is with
// the function in server/CachePolicy.h, next to the per-engine rules that now decide whether a
// conversion is wanted at all).
using umpgw::worthPreparing;

// ---- umedia -> client-catalog projection -----------------------------------
// Projects live Umedia movies into the exact catalog.json shape the Qt client consumes, so the
// existing Home/Title/Player render real content. Movies are direct streams (no episode walk) and
// carry embedded multi-audio renditions — selectable in the player via VlcVideoItem.

struct Grad { std::string g0, g1; int ga; };

// Deterministic gradient placeholder from a title (the client's ArtRect needs g0/g1/ga).
Grad gradientFor(const std::string &s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) { h ^= c; h *= 16777619u; }
    static const char *pal[][2] = {
        {"#2a3470", "#0c0e1a"}, {"#5a2a4d", "#1a0e16"}, {"#264d4d", "#0c1a1a"}, {"#4d3a26", "#1a130c"},
        {"#3a264d", "#130c1a"}, {"#264d3a", "#0c1a13"}, {"#4d2630", "#1a0c10"}, {"#26404d", "#0c151a"},
    };
    const int i = static_cast<int>(h % 8);
    return {pal[i][0], pal[i][1], static_cast<int>((h >> 3) % 360)};
}

std::vector<std::string> splitCsv(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        size_t b = cur.find_first_not_of(" \t");
        size_t e = cur.find_last_not_of(" \t");
        if (b != std::string::npos) out.push_back(cur.substr(b, e - b + 1));
        cur.clear();
    };
    for (char c : s) { if (c == ',') flush(); else cur += c; }
    flush();
    return out;
}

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

// Inverse of urlEncode. Only needed to read back a url WE encoded (the "u=" of a proxied poster in
// our own catalog), so a stray '%' with no valid hex digits is passed through rather than rejected.
std::string urlDecode(const std::string &s) {
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') { out += ' '; continue; }
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) { out += static_cast<char>(hi * 16 + lo); i += 2; continue; }
        }
        out += s[i];
    }
    return out;
}

// URL-encode a relative path but keep the '/' separators intact (each segment is encoded). Used to
// build the /local/<relpath> URL the gateway serves the user's own files from.
std::string urlEncodePath(const std::string &p) {
    std::string out, seg;
    auto flush = [&] { out += urlEncode(seg); seg.clear(); };
    for (char c : p) { if (c == '/') { flush(); out += '/'; } else seg += c; }
    flush();
    return out;
}

// Filename parsing + movie/series classification live in core/LocalMedia.h (unit-tested):
//   ump::parseLocalName, ump::isVideoExt, ump::parseEpisodeTag, ump::groupLocalMedia.

// Sidecar poster for a local file/series, as a path relative to the media root (forward-slash), or "".
// Looks for <basename>.{jpg,jpeg,png,webp} then poster/folder.{...} in the given directory.
std::string findLocalPoster(const std::string &localDir, const std::string &dirRel, const std::string &baseNoExt) {
    namespace fs = std::filesystem;
    static const char *exts[] = {".jpg", ".jpeg", ".png", ".webp"};
    auto rel = [&](const std::string &name) { return dirRel.empty() ? name : (dirRel + "/" + name); };
    auto exists = [&](const std::string &r) { std::error_code ec; return fs::exists(fs::path(localDir) / r, ec); };
    if (!baseNoExt.empty())
        for (const char *e : exts) {
            std::string r = rel(baseNoExt + e); if (exists(r)) return r;
            std::string rp = rel(baseNoExt + "-poster" + e); if (exists(rp)) return rp;
        }
    // Kodi/Jellyfin art conventions, in descending preference.
    for (const char *stem : {"poster", "folder", "cover", "fanart"})
        for (const char *e : exts) { std::string r = rel(std::string(stem) + e); if (exists(r)) return r; }
    return {};
}

// Read a capped slice of a file as text. .nfo files are tiny; the cap just guards against a pathological
// (mislabelled) huge file blocking the startup scan. Returns "" on any error.
std::string readFileCapped(const std::filesystem::path &p, size_t cap = 256 * 1024) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec) || ec) return {};
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::string out;
    out.resize(cap);
    f.read(out.data(), static_cast<std::streamsize>(cap));
    out.resize(static_cast<size_t>(f.gcount()));
    return out;
}

// Load the .nfo sidecar for a local item. For a movie file it tries <basename>.nfo then movie.nfo in
// the same directory; for a series folder it tries tvshow.nfo. Returns an empty NfoMeta when none.
ump::NfoMeta loadNfoMeta(const std::string &localDir, const std::string &dirRel,
                         const std::string &baseNoExt, bool series) {
    namespace fs = std::filesystem;
    const fs::path dir = dirRel.empty() ? fs::path(localDir) : (fs::path(localDir) / dirRel);
    std::vector<std::string> cands;
    if (series) {
        cands = {"tvshow.nfo"};
    } else {
        if (!baseNoExt.empty()) cands.push_back(baseNoExt + ".nfo");
        cands.push_back("movie.nfo");
    }
    for (const auto &c : cands) {
        std::string txt = readFileCapped(dir / c);
        if (txt.empty()) continue;
        ump::NfoMeta m = ump::parseNfo(txt);
        if (m.any()) return m;
    }
    return {};
}

// Resolve a .nfo <thumb> into something the client can load. An http(s) URL is returned verbatim
// (the caller proxies it); a relative path is resolved against the item's directory and returned as a
// /local rel only when the file actually exists under the media root. Otherwise "".
std::string resolveNfoThumb(const std::string &localDir, const std::string &dirRel, const std::string &thumb) {
    if (thumb.empty()) return {};
    if (thumb.rfind("http://", 0) == 0 || thumb.rfind("https://", 0) == 0) return thumb;
    namespace fs = std::filesystem;
    std::string rel = (dirRel.empty() ? thumb : (dirRel + "/" + thumb));
    std::error_code ec;
    if (fs::exists(fs::path(localDir) / rel, ec) && !ec) return fs::path(rel).generic_string();
    return {};
}

std::vector<std::string> scanLocalRels(const std::string &dir) {
    return umpgw::scanMediaFiles(dir).paths;
}

// Build a minimal Kodi/Jellyfin .nfo document (parseable back by core/LocalNfo). XML-escapes text.
std::string buildNfoXml(const std::string &title, int year, const std::vector<std::string> &genres,
                        const std::string &plot, const std::string &tconst, bool series) {
    auto esc = [](const std::string &s) {
        std::string o; o.reserve(s.size());
        for (char c : s) { if (c == '&') o += "&amp;"; else if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else o += c; }
        return o;
    };
    const std::string tag = series ? "tvshow" : "movie";
    std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<" + tag + ">\n";
    x += "  <title>" + esc(title) + "</title>\n";
    if (year > 0) x += "  <year>" + std::to_string(year) + "</year>\n";
    if (!plot.empty()) x += "  <plot>" + esc(plot) + "</plot>\n";
    for (const auto &g : genres) if (!g.empty()) x += "  <genre>" + esc(g) + "</genre>\n";
    if (!tconst.empty()) x += "  <uniqueid type=\"imdb\" default=\"true\">" + esc(tconst) + "</uniqueid>\n";
    x += "</" + tag + ">\n";
    return x;
}

// Sidecar subtitle files sitting next to a local video (same basename), as {relpath, langHint} pairs.
struct SubFile { std::string rel; std::string lang; };
std::vector<SubFile> findSidecarSubs(const std::string &localDir, const std::string &fileRel) {
    namespace fs = std::filesystem;
    std::vector<SubFile> out;
    std::error_code ec;
    const fs::path p(fileRel);
    const std::string dirRel = p.has_parent_path() ? p.parent_path().generic_string() : std::string();
    const std::string baseNoExt = p.stem().string();
    const fs::path dirAbs = fs::path(localDir) / dirRel;
    if (!fs::is_directory(dirAbs, ec)) return out;
    for (const auto &de : fs::directory_iterator(dirAbs, ec)) {
        if (ec) break;
        if (!de.is_regular_file(ec)) continue;
        const std::string fn = de.path().filename().string();
        const std::string ext = de.path().extension().string();
        std::string le; for (char c : ext) le += static_cast<char>(std::tolower((unsigned char)c));
        if (le != ".srt" && le != ".ass" && le != ".vtt" && le != ".ssa" && le != ".sub") continue;
        if (fn.size() <= ext.size()) continue;
        const std::string subStem = fn.substr(0, fn.size() - ext.size());
        if (subStem.rfind(baseNoExt, 0) != 0) continue;   // must share the video's basename
        // Require a separator after the basename so "Movie" doesn't match "Movie2"/"MovieTrailer".
        if (subStem.size() > baseNoExt.size()) {
            const char b = subStem[baseNoExt.size()];
            if (b != '.' && b != '_' && b != '-' && b != ' ') continue;
        }
        std::string lang = subStem.substr(baseNoExt.size());
        while (!lang.empty() && (lang.front() == '.' || lang.front() == '_' || lang.front() == '-' || lang.front() == ' '))
            lang.erase(lang.begin());
        out.push_back({ dirRel.empty() ? fn : (dirRel + "/" + fn), lang });
    }
    return out;
}

// FNV-1a hash of a string (cache filenames).
uint64_t hashStr(const std::string &s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628251ull; }
    return h;
}

// A fingerprint of the HDD's video files — their relative paths, sorted — kept in the catalog's projection
// and compared by the HDD watch. A film swapped for another keeps the file count, not this.
std::string localScanSig(const umpgw::LocalInventory &inventory) {
    std::string all;
    for (const auto &[rel,revision] : inventory.revisions) { all += rel; all += '\0'; all += revision; all += '\n'; }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(hashStr(all)));
    return buf;
}

// The lowercase host (no port, no brackets) of an absolute URL "scheme://host[:port]/...". "" on garbage.
std::string hostOf(const std::string &url) {
    const size_t s = url.find("://");
    if (s == std::string::npos) return {};
    size_t b = s + 3;
    size_t e = url.find_first_of("/?#", b);
    std::string auth = url.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (auto at = auth.find('@'); at != std::string::npos) auth = auth.substr(at + 1);   // strip userinfo
    if (!auth.empty() && auth.front() == '[') { auto c = auth.find(']'); if (c != std::string::npos) return auth.substr(1, c - 1); }  // IPv6
    if (auto col = auth.rfind(':'); col != std::string::npos) auth = auth.substr(0, col);   // strip :port
    for (auto &c : auth) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return auth;
}

// host:port with the scheme's default port filled in ("http://10.0.0.5" -> "10.0.0.5:80"), lowercased.
// The /api/img allow-list is keyed on THIS, not on hostOf: keying on the bare host meant that
// configuring any loopback source — UMP_TORRSERVER_URL=http://127.0.0.1:8090 is the default setup —
// allowed "127.0.0.1" outright, and with it every other service on the machine (Jackett on 9117, the
// gateway's own 8770, anything else listening). The port is the whole point of the restriction.
std::string hostPortOf(const std::string &url) {
    const size_t s = url.find("://");
    if (s == std::string::npos) return {};
    const bool tls = (s == 5 && url.compare(0, 5, "https") == 0);
    const size_t b = s + 3;
    const size_t e = url.find_first_of("/?#", b);
    std::string auth = url.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (auto at = auth.find('@'); at != std::string::npos) auth = auth.substr(at + 1);   // strip userinfo
    std::string host, port;
    if (!auth.empty() && auth.front() == '[') {                 // [IPv6]:port
        const auto c = auth.find(']');
        if (c == std::string::npos) return {};
        host = auth.substr(0, c + 1);
        if (c + 1 < auth.size() && auth[c + 1] == ':') port = auth.substr(c + 2);
    } else if (const auto col = auth.rfind(':'); col != std::string::npos) {
        host = auth.substr(0, col);
        port = auth.substr(col + 1);
    } else {
        host = auth;
    }
    if (host.empty()) return {};
    if (port.empty()) port = tls ? "443" : "80";
    for (auto &c : host) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return host + ":" + port;
}

// Is `host` a private/loopback/link-local IP literal (or localhost)? Used to block the /api/img proxy
// from being an SSRF pivot to arbitrary internal services. A literal-IP check (not DNS) covers the
// common targets (127/10/192.168/172.16-31/169.254/::1); hostnames are allowed (legit CDNs/servers).
bool isPrivateHostLiteral(const std::string &host) {
    if (host == "localhost" || host == "::1" || host == "0.0.0.0") return true;
    int a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(host.c_str(), "%d.%d.%d.%d", &a, &b, &c, &d) != 4) return false;   // not an IPv4 literal
    if (a == 127 || a == 10 || a == 0) return true;
    if (a == 192 && b == 168) return true;
    if (a == 169 && b == 254) return true;                  // link-local / cloud metadata
    if (a == 172 && b >= 16 && b <= 31) return true;
    return false;
}

// A whole file into `out` with one read into a buffer of its size (the cache hits of /api/img: an
// ostringstream over rdbuf() copied each cover twice through a growing buffer). False when it cannot be
// opened — then `out` is left empty.
bool readWholeFile(const std::string &path, std::string &out) {
    out.clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff n = f.tellg();
    if (n < 0) return false;
    out.resize(static_cast<size_t>(n));
    f.seekg(0);
    if (n > 0 && !f.read(out.data(), n)) { out.clear(); return false; }
    return true;
}

// Image type from the leading magic bytes, or "" when the bytes are not any image we serve. Used by
// /api/img to refuse caching a non-image (an upstream's HTML error page answered with a 200) and to
// report the real type instead of labelling everything image/jpeg.
std::string imageMimeOf(const std::string &b) {
    auto at = [&](size_t i) { return static_cast<unsigned char>(b[i]); };
    if (b.size() >= 3  && at(0) == 0xFF && at(1) == 0xD8 && at(2) == 0xFF)               return "image/jpeg";
    if (b.size() >= 8  && b.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) == 0)                  return "image/png";
    if (b.size() >= 12 && b.compare(0, 4, "RIFF") == 0 && b.compare(8, 4, "WEBP") == 0)  return "image/webp";
    if (b.size() >= 6  && (b.compare(0, 6, "GIF87a") == 0 || b.compare(0, 6, "GIF89a") == 0)) return "image/gif";
    return {};
}

// Rewrite a poster URL to go through the gateway's caching image proxy. "__IMGHOST__" is replaced
// with the request's own host when /api/catalog is served, so the client loads (cached) images from
// the gateway over the LAN instead of hitting umedia each time.
std::string proxiedPoster(const std::string &url) {
    if (url.empty()) return url;
    return "__IMGHOST__/api/img?u=" + urlEncode(url);
}

// Per-episode metadata (RU episode names + TMDB still frames) now lives in umpgw::EpisodeMetaStore
// (server/EpisodeMeta.h): data/episode_map.json is its offline SEED, and it fills the rest on demand
// through the TMDB relay into gwCacheRoot()/episode_meta.json. It used to be ONLY the offline file,
// read once per process — a series outside it (every one the user was actually watching on
// 2026-09-23) had no names and no frames anywhere, and adding one meant a manual tool run + restart.

// Overlay the episode metadata onto a season's episode array (entries matched by episode number "n"):
// a real RU name replaces the source's label (only when `overrideTitles` — umedia/torrent labels are
// junk like "s01e01", but a Jellyfin/Plex/local library ships the user's OWN curated episode names,
// which must win), and a still frame lands in "still" (proxied via /api/img so it caches;
// "__IMGHOST__" resolved to `imghost` when non-empty). The overlay only UPGRADES — the source's
// label/poster stay wherever the store has no entry, an empty name, or no still. Reads only: fetching
// is the caller's decision (EpisodeMetaStore::ensure), this never touches the network.
void overlayEpisodeMeta(json &eps, const std::string &tconst, int season, const std::string &imghost,
                        const umpgw::EpisodeMetaStore &meta, bool overrideTitles = true) {
    if (tconst.empty() || !eps.is_array() || eps.empty()) return;
    const json se = meta.season(tconst, season);
    if (se.empty()) return;
    std::unordered_map<int, const json *> byNum;
    for (const auto &ep : se)
        if (ep.is_object() && ep.contains("n") && ep["n"].is_number_integer())
            byNum[ep["n"].get<int>()] = &ep;
    for (auto &e : eps) {
        if (!e.is_object() || !e.contains("n") || !e["n"].is_number_integer()) continue;
        auto f = byNum.find(e["n"].get<int>());
        if (f == byNum.end()) continue;
        const std::string name  = f->second->value("name", std::string());
        const std::string still = f->second->value("still", std::string());
        auto summary=f->second->value("overview",std::string());
        if (!summary.empty() && (e.value("overview",std::string()).empty() || e.value("externalOverview",false))) {
            e["overview"]=std::move(summary); e["externalOverview"]=true;
        }
        if (overrideTitles && !name.empty() && e.value("title",std::string()) != name) {
            if (!e.contains("sourceTitle")) e["sourceTitle"] = e.value("title",std::string());
            e["title"] = name;
        }
        if (!still.empty() && (!e.contains("still") || !e["still"].is_string() || e["still"].get<std::string>().empty())) {
            std::string ps = proxiedPoster(still);
            if (!imghost.empty())
                if (size_t p = ps.find("__IMGHOST__"); p != std::string::npos) ps.replace(p, 11, imghost);
            e["still"] = std::move(ps);
        }
    }
}

// An older saved snapshot can already contain external stills for a differently cut season.
void restoreSourceEpisodeMetadata(json &seasons) {
    if (!seasons.is_object()) return;
    for (auto &rows : seasons) {
        if (!rows.is_array()) continue;
        for (auto &episode : rows) {
            if (!episode.is_object()) continue;
            if (episode.value("externalOverview",false)) { episode.erase("overview"); episode.erase("externalOverview"); }
            const auto label = episode.find("sourceTitle");
            if (label != episode.end() && label->is_string()) {
                episode["title"] = *label;
                episode.erase("sourceTitle");
            }
            auto still = episode.value("still",std::string());
            constexpr std::string_view proxy = "/api/img?u=";
            const auto at = still.find(proxy);
            if (at != std::string::npos) still = urlDecode(still.substr(at + proxy.size()));
            if (still.starts_with("https://image.tmdb.org/") || still.starts_with("http://image.tmdb.org/"))
                episode.erase("still");
        }
    }
}

// The IMDb tconst of a catalog SERIES title, for the episode-metadata overlay: its own imdbId when
// it has one (chart cards, cross-source merges), else — for the umedia/torrent listings that enrich()
// could not match (the 25 `userial_*` cards on 2026-09-23: Коломбо, Бобр добр, …) — the resolver, by
// the title's umedia ref first (the crawl record carries the original title), then by its own
// title/original title/year. Only umedia/torrent titles are guessed at: a Jellyfin/Plex/local library
// is the user's own curated metadata, and a fuzzy guess must not put a stranger's frames on it.
// `guessed` (optional) = the answer is the resolver's, not the title's own id.
std::string tconstForCatalogTitle(const umpgw::TconstResolver &resolver, const std::string &id, const json &t,
                                  const std::map<std::string, std::string> &idToRef, bool *guessed = nullptr) {
    if (guessed) *guessed = false;
    if (!t.is_object()) return {};
    const std::string own = t.value("imdbId", std::string());
    if (umpgw::isTconst(own)) return own;
    if (id.rfind("imdb_", 0) == 0 && umpgw::isTconst(id.substr(5))) return id.substr(5);
    const std::string src = t.value("source", std::string());
    if (src != "umedia" && src != "torrent") return {};
    std::string tc;
    if (auto it = idToRef.find(id); it != idToRef.end()) tc = resolver.forRef(it->second);
    if (tc.empty())
        tc = resolver.forTitle(t.value("title", std::string()), t.value("origTitle", std::string()), t.value("year", 0));
    if (guessed) *guessed = !tc.empty();
    return tc;
}

// Re-apply the episode metadata to every series in a catalog document (the "episodes" tree), the same
// way buildUmediaCatalog's overlay block does. Returns how many season listings it touched.
int overlayCatalogEpisodes(json &cat, const umpgw::EpisodeMetaStore &meta, const umpgw::TconstResolver &resolver,
                           const std::map<std::string, std::string> &idToRef) {
    if (!cat.is_object() || !cat.contains("titles") || !cat["titles"].is_object()
        || !cat.contains("episodes") || !cat["episodes"].is_object()) return 0;
    int touched = 0;
    json &episodes = cat["episodes"];
    for (auto &[id, t] : cat["titles"].items()) {
        if (!t.is_object() || t.value("type", std::string()) != "series") continue;
        if (!episodes.contains(id) || !episodes[id].is_object() || episodes[id].empty()) continue;
        if (t.value("sourceEpisodeOrder",false)) continue;
        const std::string tc = tconstForCatalogTitle(resolver, id, t, idToRef);
        if (tc.empty()) continue;
        // umedia/torrent listings label episodes "s01e01"-style — replace those with real RU names. A
        // Jellyfin/Plex/Emby/local library carries the user's own curated episode metadata: only FILL
        // stills there, never overwrite its names.
        const std::string src = t.value("source", std::string());
        const bool overrideTitles = (src == "umedia" || src == "torrent");
        for (auto &[sk, epArr] : episodes[id].items()) {
            int sn = 0;
            try { sn = std::stoi(sk); } catch (...) { continue; }
            overlayEpisodeMeta(epArr, tc, sn, std::string(), meta, overrideTitles);
            ++touched;
        }
    }
    return touched;
}

// Episode number embedded in a "sNNeMM" tag anywhere in the title -> MM+1 encoded as (MM, found).
// Umedia formats episodes of some series as "<ShowTitle> s01e07" rather than a leading "07. ..."
// prefix; for a show whose own display title starts with digits (e.g. "1899", "11/22/63") that tag
// is the only reliable place to read the per-episode index from, since the title's leading digits
// belong to the show, not the episode. Returns {-1, false} when no tag is present at all, NOT 0 —
// a genuine "s01e00" pilot/prologue tag must parse as "found, value 0", distinguishable from
// "no tag found here", or a real episode 0 gets silently treated as absent (see leadingNum).
std::pair<int, bool> sxxexxNum(const std::string &title) {
    for (size_t i = 0; i + 1 < title.size(); ++i) {
        if ((title[i] == 's' || title[i] == 'S') && std::isdigit(static_cast<unsigned char>(title[i + 1]))) {
            size_t j = i + 1;
            while (j < title.size() && std::isdigit(static_cast<unsigned char>(title[j]))) ++j;
            if (j >= title.size() || (title[j] != 'e' && title[j] != 'E')) continue;
            size_t k = j + 1;
            std::string d;
            while (k < title.size() && std::isdigit(static_cast<unsigned char>(title[k]))) d += title[k++];
            if (d.empty()) continue;
            try { return {std::stoi(d), true}; } catch (...) { continue; }
        }
    }
    return {-1, false};
}

// Leading episode number in "03. Name" -> {3, true} ({0, false} if none found). Checked only after
// sxxexxNum finds nothing, because a bare leading-digit scan can't tell a per-episode prefix from a
// digit-leading show title (see sxxexxNum's comment) — sNNeMM, when present, is unambiguous and
// takes priority, including a genuine tagged "e00" (episode 0), which must win over the
// leading-digit fallback the same as any other tagged value even though its numeric value is 0.
// Returns (value, found) rather than overloading 0 as a magic "not found" — a genuine episode 0
// must be reported as found, not silently coerced into "unparseable" the way iter 13's "100 шагов"
// bug did (its lone s01e00 pilot fell through to a leading-digit misread of the show's own "100").
std::pair<int, bool> leadingNum(const std::string &title) {
    if (const auto [tagged, found] = sxxexxNum(title); found) return {tagged, true};
    size_t i = 0;
    while (i < title.size() && std::isspace(static_cast<unsigned char>(title[i]))) ++i;
    std::string d;
    while (i < title.size() && std::isdigit(static_cast<unsigned char>(title[i]))) d += title[i++];
    if (d.empty()) return {0, false};
    try { return {std::stoi(d), true}; } catch (...) { return {0, false}; }
}

// Resolves the "no parseable number" fallback slot for an episode, given every number that
// leadingNum() explicitly parsed elsewhere in the same season (`claimed`) plus any fallback
// slots already handed out (`used`, filled in by the caller as it emits episodes). A stray
// cross-season/unlabeled item (e.g. a rerun or a misfiled episode from a different year sitting
// inside this series' listing on umedia's side) has no leadingNum() of its own, so the caller
// wants to fall back to its raw position (`en + 1`). But umedia's raw order is not guaranteed
// monotonic with respect to titles that DO carry an explicit "NN. ..." prefix — a stray item can
// sit *before* a real "01. ..." entry, so the naive `en + 1` fallback can collide with a number
// a later item will legitimately parse via leadingNum(). Checking `claimed` (pre-scanned over the
// whole list up front) as well as `used` (built incrementally) means the fallback dodges both
// already-assigned numbers and ones a not-yet-visited explicit title still owns, so an explicit
// leadingNum() always wins the number no matter which side of the stray item it falls on.
int nextFreeEpisodeNum(int candidate, const std::unordered_set<int> &claimed, const std::unordered_set<int> &used) {
    while (claimed.count(candidate) || used.count(candidate)) ++candidate;
    return candidate;
}

// True when a leading-digit run parsed from every (or all-but-one) playable episode's raw title is
// the SAME constant value: the signature of leadingNum()'s plain digit-scan misreading a
// digit-leading SHOW title (e.g. "1812. Фильм 1. ...", "2017 Предсказания. 1 серия ...") rather
// than an actual per-episode prefix. A genuine "NN. Name" numbering scheme necessarily varies
// across a season (Columbo: 1, 2, 3, ...; KVN: 1, 2, ..., 11) — it only ever repeats the same
// number when there's exactly one episode, which is too short a season for this signal to matter.
// Requires at least 3 episodes so a legitimately-short season isn't misjudged from too few samples,
// and requires the SAME value to recur in >=80% of episodes (not literally all) so a lone stray
// title elsewhere in the season (like the KVN cross-season item, handled separately by
// nextFreeEpisodeNum/claimed) doesn't block detection of the constant-value pattern.
bool looksLikeConstantMisread(const std::vector<int> &parsedLeadingNums) {
    if (parsedLeadingNums.size() < 3) return false;
    std::unordered_map<int, int> counts;
    for (int v : parsedLeadingNums) ++counts[v];
    int bestVal = 0, bestCount = 0;
    for (const auto &[v, c] : counts) if (c > bestCount) { bestVal = v; bestCount = c; }
    (void)bestVal;
    return bestCount * 5 >= static_cast<int>(parsedLeadingNums.size()) * 4;   // >= 80%
}

// Case/whitespace-folded title, for an exact-content comparison ignoring only cosmetic noise.
// Mirrors UmediaAdapter.cpp's foldedTitle (same fold, same purpose — see looksLikeQualityVariants).
std::string foldedTitle(const std::string &title) {
    std::string out;
    out.reserve(title.size());
    for (unsigned char c : title) if (!std::isspace(c)) out += static_cast<char>(std::tolower(c));
    return out;
}

// True when a flat "episode" list handed to /api/umedia/series is really a single film exposed as
// several quality/release variants, not a genuine multi-episode listing. Mirrors
// UmediaAdapter.cpp's looksLikeQualityVariants (core/'s getOffers already applies the same signal to
// pick a single stream for /api/streams; this lets the series listing agree instead of still
// advertising it as a 2-"episode" season — see iter notes on umedia cat_id=251/"Начало"/Inception: an
// HD 1080p .mkv and an HDRip .avi, both titled exactly "Начало", neither carrying any episode number).
// Same conjunction of signals as the adapter-side check: every playable child shares the identical
// raw title AND not one of them has a parseable leading/tagged episode number.
bool looksLikeQualityVariants(const std::vector<ump::SearchResult> &chans) {
    std::vector<const ump::SearchResult *> eps;
    for (const auto &c : chans) if (c.isPlayable) eps.push_back(&c);
    if (eps.size() < 2) return false;
    const std::string first = foldedTitle(eps.front()->rawTitle);
    if (first.empty()) return false;
    for (const auto *ep : eps) {
        if (foldedTitle(ep->rawTitle) != first) return false;
        if (const auto [v, found] = leadingNum(ep->rawTitle); found) { (void)v; return false; }
    }
    return true;
}

// Quality-rank-only counterpart of the qualityOf() lambda used elsewhere for the movie-card dedup
// (same tag set/ordering); pulled out as a free function so collapseQualityVariantRuns below can
// share it without capturing a local lambda.
int qualityRankOf(const std::string &ref) {
    if (ref.find("2160p") != std::string::npos || ref.find("UHD") != std::string::npos) return 1;
    if (ref.find("1080p") != std::string::npos) return 4;
    if (ref.find("720p") != std::string::npos)  return 3;
    if (ref.find("480p") != std::string::npos)  return 2;
    return 3;
}

// Season-descent counterpart of looksLikeQualityVariants — mirrors UmediaAdapter.cpp's
// collapseQualityVariantRuns (same algorithm, same rationale: the all-or-nothing check above is
// the right shape for a flat top-level listing that turns out to be one movie's alternate encodes,
// but is unsafe applied whole-sale to a real season, which can legitimately mix genuinely-distinct
// numbered episodes with a handful of quality-duplicated ones sitting next to each other in umedia's
// node order). Collapses only RUNS of adjacent entries that share a folded title and, individually,
// carry no parseable episode number (leadingNum found nothing) — a run of length 1 passes through
// unchanged, a run of length >= 2 collapses to its single qualityRankOf()-best member. Adjacency-only
// (not a global groupby) so two unrelated episodes that happen to reuse a generic numberless
// placeholder title far apart in a long list are never mistaken for the same upload's duplicate
// encodes — see the core-adapter twin's comment for the full rationale.
std::vector<const ump::SearchResult *> collapseQualityVariantRuns(const std::vector<const ump::SearchResult *> &eps) {
    auto isRunEligible = [](const ump::SearchResult *ep) {
        const auto [v, found] = leadingNum(ep->rawTitle);
        (void)v;
        return !found;
    };
    auto bestOf = [](const std::vector<const ump::SearchResult *> &run) {
        const ump::SearchResult *best = run.front();
        int bestRank = qualityRankOf(best->sourceRef);
        for (const auto *ep : run) {
            const int r = qualityRankOf(ep->sourceRef);
            if (r > bestRank) { bestRank = r; best = ep; }
        }
        return best;
    };

    std::vector<const ump::SearchResult *> out;
    std::vector<const ump::SearchResult *> run;
    std::string runTitle;
    for (const auto *ep : eps) {
        const bool eligible = isRunEligible(ep);
        const std::string folded = eligible ? foldedTitle(ep->rawTitle) : std::string();
        if (!run.empty() && eligible && !folded.empty() && folded == runTitle) {
            run.push_back(ep);
            continue;
        }
        if (run.size() >= 2) out.push_back(bestOf(run));
        else if (run.size() == 1) out.push_back(run.front());
        run.clear();
        if (eligible && !folded.empty()) {
            run.push_back(ep);
            runTitle = folded;
        } else {
            out.push_back(ep);
        }
    }
    if (run.size() >= 2) out.push_back(bestOf(run));
    else if (run.size() == 1) out.push_back(run.front());
    return out;
}

// Season number out of a season NODE's title -> N (0 if none found). Mirrors UmediaAdapter.cpp's
// seasonLabelNumber (same rationale: real umedia season nodes are word-prefixed — "Сезон 01",
// "Season 01" — never a bare leading digit, so leadingNum() (front-scan only) returns nothing for
// them and a naive caller falls through to trusting umedia's own node ORDER as the season number.
// That is unsafe: umedia's season listing can have gaps (e.g. The Simpsons, cat_id=1428, has no
// "Season 32" node — Season 31 at position 31 is directly followed by Season 33 at position 32), so
// positional indexing quietly serves season 33's content while labeling it season 32. Take the LAST
// run of digits in the title instead of the first, which matches both the real word-prefixed form
// and synthetic digit-leading fixtures ("1 сезон").
int seasonLabelNumber(const std::string &title) {
    if (const auto [tagged, found] = sxxexxNum(title); found) return tagged;
    size_t i = title.size();
    while (i > 0 && !std::isdigit((unsigned char)title[i - 1])) --i;
    size_t end = i;
    while (i > 0 && std::isdigit((unsigned char)title[i - 1])) --i;
    if (i == end) return 0;   // no digits anywhere in the title
    try { return std::stoi(title.substr(i, end - i)); } catch (...) { return 0; }
}

// Deterministic FNV-1a hash → hex. Stable across runs/platforms (unlike std::hash), so a persisted
// profile PIN hash still verifies after a restart. Salted per-profile by the caller. Not a crypto KDF —
// adequate only for a home 4-digit parental PIN that stops a kid, never reversibly stored.
std::string fnv1aHex(const std::string &s) {
    unsigned long long h = 1469598103934665603ULL;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    static const char *hex = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) { out[i] = hex[h & 0xF]; h >>= 4; }
    return out;
}

// An age rating label on the Russian scale ("16+" -> 16, "PG-13" -> 12, "" -> 0). Shared by the catalog
// age-gate and the parental playback reject so both classify a title's rating identically. Unrated is
// 0 here — the adult cap lets it through; the kids list tells unrated apart (umpgw::ageFromLabel, -1).
int parseAge(const std::string &a) {
    return std::max(0, umpgw::ageFromLabel(a));
}

// Wall-clock epoch milliseconds (for snapshot builtAt / observability timestamps).
long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch()).count();
}

// Human-facing label for a SourceError + whether it's worth a retry. Lets /api/streams tell a client
// "the source timed out, try again" apart from "this title genuinely isn't available here".
const char *sourceErrorStr(ump::SourceError e) {
    switch (e) {
        case ump::SourceError::Network:     return "network";
        case ump::SourceError::NotFound:    return "not_found";
        case ump::SourceError::Parse:       return "parse";
        case ump::SourceError::RateLimited: return "rate_limited";
        case ump::SourceError::Unsupported: return "unsupported";
        case ump::SourceError::Expired:     return "expired";
        case ump::SourceError::Blocked:     return "blocked";
        case ump::SourceError::BrowserVerification: return "browser_verification";
    }
    return "error";
}
bool sourceErrorRetryable(ump::SourceError e) {
    return e == ump::SourceError::Network || e == ump::SourceError::RateLimited
        || e == ump::SourceError::Expired || e == ump::SourceError::Parse;
}

// A resolved-stream header that carries upstream auth and must NOT be echoed to clients in the
// /api/streams body (it's only needed server-side by the downloader). Keeps player-needed headers like
// Referer/User-Agent. NOTE: URL-embedded tokens (Jellyfin api_key=, Plex X-Plex-Token=, Xtream path) are
// inherent to direct-play and remain in videoUrl — this strips the HEADER channel a future adapter could
// leak through (e.g. an Authorization header), which the verbatim copy previously exposed.
bool isSecretHeader(const std::string &k) {
    std::string lk;
    for (char c : k) lk += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lk == "authorization" || lk == "cookie" || lk == "set-cookie"
        || lk.find("token") != std::string::npos || lk.find("api_key") != std::string::npos
        || lk.find("apikey") != std::string::npos;
}

// Source name a catalog id belongs to, derived from its prefix. Used to honor a client's &src= offer
// preference on /api/streams, and kept in sync with the projection prefixes + the merge's srcRank.
std::string sourceOfId(const std::string &id) {
    auto p = [&](const char *s) { return id.rfind(s, 0) == 0; };
    if (p("umedia_") || p("userial_")) return "umedia";
    if (p("jelly_"))    return "jellyfin";
    if (p("emby_"))     return "emby";
    if (p("plex_"))     return "plex";
    if (p("xtream_"))   return "xtream";
    if (p("subsonic_")) return "subsonic";
    if (p("dlna_"))     return "dlna";
    if (p("local_"))    return "local";
    if (p("music_"))    return "music";
    if (p("podcast_"))  return "podcast";
    return {};
}

// One personal-server or audio card as buildUmediaCatalog projects it (Jellyfin, Plex, Subsonic, YouTube
// Music…): the title and, for a browsable item, its episode tree from epsOf — one EpRow per episode.
// The IMDb wiring (rating, owner-pinned match, chart cross-ref) is the caller's, since it needs the
// build's per-run state. The YouTube Music shelf refresh builds its cards with this too, so a refreshed
// shelf holds exactly the cards a build would.
//
// A track says more than an episode: who sings it, how long it is, its own picture (a YouTube Music
// playlist mixes artists and covers) — what the music page lists under each title. durSec -1 = the
// source does not say, and the row then carries no `durSec` at all.
struct EpRow {
    int s = 1, n = 0;
    std::string title, artist;
    int durSec = -1;
    std::string thumb;   // the source's own URL; the row gets it proxied, as `still`
    std::string vid;     // a YouTube Music track's videoId: what playing this row plays (the adapter's pin)
    EpRow(int s_, int n_, std::string title_, std::string artist_ = {}, int durSec_ = -1, std::string thumb_ = {},
          std::string vid_ = {})
        : s(s_), n(n_), title(std::move(title_)), artist(std::move(artist_)), durSec(durSec_), thumb(std::move(thumb_)),
          vid(std::move(vid_)) {}
};
struct ProjectedCard { json title; json episodes; };   // episodes: null for a movie

// "3:52", "1:02:03" — a track's length as the player and the music page print it.
std::string clockOf(int sec) {
    if (sec <= 0) return {};
    const int h = sec / 3600, m = (sec / 60) % 60, s = sec % 60;
    char buf[24];
    if (h > 0) std::snprintf(buf, sizeof buf, "%d:%02d:%02d", h, m, s);
    else std::snprintf(buf, sizeof buf, "%d:%02d", m, s);
    return buf;
}

// A projected card's episode tree, {"<season>": [{n, title, dur, watched, current, progress, ga}…]} (+ artist,
// durSec, still, vid when the row knows them), from its EpRows. /api/umedia/series answers a YouTube Music
// album the catalog does not hold with these same rows, so the player cannot tell a shelf card's tracks from
// a fetched list.
json episodeTreeOf(const std::vector<EpRow> &eps) {
    json epObj = json::object();
    for (const auto &r : eps) {
        const int s = r.s > 0 ? r.s : 1;
        const std::string sk = std::to_string(s);
        if (!epObj.contains(sk)) epObj[sk] = json::array();
        json e;
        e["n"] = r.n; e["title"] = r.title; e["dur"] = clockOf(r.durSec);
        if (r.durSec >= 0) e["durSec"] = r.durSec;
        if (!r.artist.empty()) e["artist"] = r.artist;
        if (!r.thumb.empty()) e["still"] = proxiedPoster(r.thumb);
        if (!r.vid.empty()) e["vid"] = r.vid;
        e["watched"] = false; e["current"] = false; e["progress"] = 0.0;
        e["ga"] = (100 + static_cast<int>(epObj[sk].size()) * 16) % 360;
        epObj[sk].push_back(e);
    }
    return epObj;
}

// Shelf rows from before the track rows said who sings and how long (no row of any YouTube Music card
// carries durSec): the music page would list bare titles until the next daily refresh, so such a shelf
// is refreshed right after a start instead.
bool ytmRowsPredateTrackInfo(const json &cat) {
    if (!cat.is_object()) return false;
    const auto eps = cat.find("episodes");
    if (eps == cat.end() || !eps->is_object()) return false;
    bool any = false;
    for (auto it = eps->begin(); it != eps->end(); ++it) {
        if (it.key().rfind("ytm_", 0) != 0 || !it->is_object()) continue;
        const auto s1 = it->find("1");
        if (s1 == it->end() || !s1->is_array()) continue;
        for (const auto &row : *s1) {
            if (!row.is_object()) continue;
            if (row.contains("durSec")) return false;
            any = true;
        }
    }
    return any;
}

// Signed in, the published catalog carries the account's «Музыка» shelves (musicRows); signed out it does
// not. A catalog that disagrees — built before the cookies were set up, or after they stopped working — has
// its shelf refreshed right after a start, not a day later.
bool ytmAccountShelvesStale(const json &cat, bool signedIn) {
    const bool has = cat.is_object() && cat.contains("musicRows") && cat["musicRows"].is_array() && !cat["musicRows"].empty();
    return has != signedIn;
}

ProjectedCard projectServerCard(const ump::SearchResult &r, const std::string &sourceName, const std::string &descNoun,
                                const std::function<std::vector<EpRow>(const std::string &)> &epsOf) {
    const std::string id = r.sourceRef;
    const bool isSeries = r.isBrowsable;
    const Grad g = gradientFor(r.rawTitle);
    ProjectedCard c;
    json &t = c.title;
    t["id"] = id; t["title"] = r.rawTitle; t["type"] = isSeries ? "series" : "movie";
    t["source"] = sourceName; t["dub"] = sourceName;
    t["year"] = r.year ? *r.year : 0; t["tmdb"] = 0.0; t["imdb"] = 0.0; t["age"] = "";
    t["quality"] = ""; t["qualities"] = json::array();
    t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga; t["available"] = true;
    json genres = json::array();
    if (r.genresCsv) for (const auto &g2 : splitCsv(*r.genresCsv)) genres.push_back(g2);
    t["genres"] = genres;
    std::string desc = r.overview ? *r.overview : std::string();
    if (desc.empty()) desc = (isSeries ? "Сериал с вашего " : "Фильм с вашего ") + descNoun + ".";
    t["desc"] = desc;
    if (r.posterUrl) t["poster"] = proxiedPoster(*r.posterUrl);
    if (isSeries) {
        const std::vector<EpRow> eps = epsOf(id);
        json epObj = episodeTreeOf(eps);
        t["seasons"] = static_cast<int>(epObj.size());
        t["runtime"] = std::to_string(eps.size()) + " серий";
        c.episodes = std::move(epObj);
    } else {
        t["seasons"] = 0;
        t["runtime"] = std::string();
    }
    return c;
}

// The YouTube Music home feed (docs/24): what the «YouTube Music» shelf lists, and a card's tracks as
// its episodes (one season) — shared by buildUmediaCatalog, the shelf refresh and /api/umedia/series.
// No tracks = `err` (when given) says why.
constexpr int kYtmShelfCap = 60;
std::vector<EpRow> ytmTrackTuples(ump::YouTubeMusicAdapter &ytm, const std::string &ref,
                                  ump::SourceError *err = nullptr) {
    std::vector<EpRow> v;
    auto t = ytm.tracks(ref);
    if (!t) { if (err) *err = t.error(); return v; }
    // durationSec 0 = InnerTube did not say: still written (as 0), so the row reads as one that knows.
    for (const auto &tr : *t)
        v.emplace_back(1, tr.number, tr.title, tr.artist, std::max(0, tr.durationSec), tr.thumb, tr.videoId);
    return v;
}

// A track list already in hand (a shelf of songs, the liked songs, a radio) as episode rows: no request.
std::vector<EpRow> ytmRowsOf(const std::vector<ump::YouTubeMusicAdapter::Track> &songs) {
    std::vector<EpRow> v;
    v.reserve(songs.size());
    int n = 0;
    for (const auto &tr : songs)
        v.emplace_back(1, ++n, tr.title, tr.artist, std::max(0, tr.durationSec), tr.thumb, tr.videoId);
    return v;
}

// SIGNED IN (docs/24 «Личная музыка»): the «Музыка» tab out of the account, shelf by shelf —
//   «Понравившееся»          the liked songs: one list card, its tracks shown as cards of their own (tracks)
//   «Ваши плейлисты»         the account's playlists (no shelf when it has none with tracks)
//   «Миксы для вас»          the account's mixes (FEmusic_mixed_for_you: My Mix 1…, Supermix, the mood mixes)
//   the account's own shelves of the home feed — «Слушать снова», «Быстрый выбор», «Открытия дня»… (kYtmFirst)
//   «Радио»                  the radio of each of the first liked songs (of the first quick picks without likes)
//   the rest of the feed     in its own order
//   «История YouTube Music»  what the account played lately (one list card; tracks)
// The feed's shelves carry YouTube's titles in Russian (ytmShelfTitleRu); albums, playlists and mixes are
// cards, a shelf of songs or music videos is ONE list the gateway assembled (gatewayListRef, no request of its
// own; tracks). The «YouTube Music» row of homeRows (the Home tab) = the first cards of the feed. A card is
// projected once, wherever it shows up first; its track list is one InnerTube call — kYtmShelfCap of them,
// as for the anonymous shelf, spent on the account's own shelves first — the lists already in hand cost none.
// A list keeps its first kYtmListCap tracks (the liked songs kYtmLikedCap): every row is in the catalog the TV
// downloads. Every track row carries its videoId: playing the row plays exactly that song (the adapter's pin).
constexpr int kYtmRadioCards = 6;
constexpr int kYtmHomeRowCap = 20;
constexpr int kYtmShelfCards = 8;
constexpr int kYtmMixCards = 10;
constexpr std::size_t kYtmListCap = 50;
constexpr std::size_t kYtmLikedCap = 200;
umpgw::YtmShelf fetchYtMusicPersonal(ump::YouTubeMusicAdapter &ytm, std::string &err) {
    using Track = ump::YouTubeMusicAdapter::Track;
    using Section = ump::YouTubeMusicAdapter::HomeSection;
    static const char *kYtmFirst[] = {"Mixed for you", "Listen again", "Quick picks", "Your daily discover",
                                      "Keep listening", "Forgotten favorites", "From your library"};
    umpgw::YtmShelf out;
    std::set<std::string> projected;
    int budget = kYtmShelfCap;
    // "Artist A, Artist B, Artist C" — what a list of many artists says under its title (as YouTube's mixes do).
    const auto artistsOf = [](const std::vector<Track> &songs) {
        std::vector<std::string> names;
        for (const auto &t : songs) {
            if (t.artist.empty() || std::find(names.begin(), names.end(), t.artist) != names.end()) continue;
            names.push_back(t.artist);
            if (names.size() >= 4) break;
        }
        std::string s;
        for (const auto &n : names) s += (s.empty() ? "" : ", ") + n;
        return s;
    };
    // An album / playlist card of the feed: its track list is one browse call.
    const auto addCard = [&](const ump::SearchResult &r) -> bool {
        if (projected.count(r.sourceRef)) return true;
        if (budget <= 0 || g_shuttingDown) return false;
        --budget;
        ProjectedCard c = projectServerCard(r, "ytmusic", "YouTube Music", [&](const std::string &ref) {
            std::vector<EpRow> v = ytmTrackTuples(ytm, ref);
            if (v.size() > kYtmListCap) v.erase(v.begin() + kYtmListCap, v.end());
            return v;
        });
        out.titles[r.sourceRef] = std::move(c.title);
        if (!c.episodes.is_null()) out.episodes[r.sourceRef] = std::move(c.episodes);
        projected.insert(r.sourceRef);
        return true;
    };
    // A list whose tracks are in hand: one card, no request.
    const auto addList = [&](const std::string &ref, const std::string &title, const std::string &desc,
                             const std::vector<Track> &songs, std::size_t cap = kYtmListCap) {
        if (songs.empty() || projected.count(ref)) return;
        ump::SearchResult r;
        r.rawTitle = title;
        r.sourceRef = ref;
        r.isBrowsable = true;
        if (!desc.empty()) r.overview = desc;
        for (const auto &t : songs) if (!t.thumb.empty()) { r.posterUrl = t.thumb; break; }
        std::vector<EpRow> rows = ytmRowsOf(songs);
        if (rows.size() > cap) rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(cap), rows.end());
        ProjectedCard c = projectServerCard(r, "ytmusic", "YouTube Music", [&](const std::string &) { return rows; });
        out.titles[ref] = std::move(c.title);
        if (!c.episodes.is_null()) out.episodes[ref] = std::move(c.episodes);
        projected.insert(ref);
    };
    const auto row = [&](const std::string &key, const std::string &title, std::vector<std::string> items, bool tracks) {
        if (!items.empty()) out.musicRows.push_back(umpgw::YtmRow{key, title, std::move(items), tracks});
    };
    std::vector<std::string> problems;
    const auto note = [&](const std::string &what, ump::SourceError e) { problems.push_back(what + ": " + sourceErrorStr(e)); };

    // The library: liked songs, own playlists, history.
    std::vector<Track> liked, history;
    if (auto t = ytm.tracks(ump::YouTubeMusicAdapter::kLikedRef)) liked = std::move(*t);
    else if (t.error() != ump::SourceError::NotFound) note("liked songs", t.error());
    if (auto t = ytm.tracks(ump::YouTubeMusicAdapter::kHistoryRef)) history = std::move(*t);
    else if (t.error() != ump::SourceError::NotFound) note("history", t.error());
    std::vector<ump::SearchResult> own, mixes;
    if (auto p = ytm.libraryPlaylists(24)) own = std::move(*p);
    else note("own playlists", p.error());
    // The account's mixes have a page of their own: the feed shows its «Mixed for you» shelf only some days.
    if (auto m = ytm.mixedForYou(kYtmMixCards)) mixes = std::move(*m);
    else note("mixes", m.error());
    // The personal home feed, shelf by shelf (~3 shelves a page, 5-7 pages a day).
    std::vector<ump::YouTubeMusicAdapter::HomeSection> sections;
    if (auto h = ytm.homeSections(6)) sections = std::move(*h);
    else note("home feed", h.error());
    if (g_shuttingDown) { err = "shutting down"; return umpgw::YtmShelf{}; }

    // «Понравившееся»
    addList(ump::YouTubeMusicAdapter::kLikedRef, "Понравившиеся треки", artistsOf(liked), liked, kYtmLikedCap);
    if (!liked.empty()) row("ytm_liked", "Понравившееся", {ump::YouTubeMusicAdapter::kLikedRef}, true);
    // «Ваши плейлисты»
    {
        std::vector<std::string> ids;
        for (const auto &r : own) if (addCard(r)) ids.push_back(r.sourceRef);
        row("ytm_playlists", "Ваши плейлисты", std::move(ids), false);
    }
    // «Миксы для вас» — from their own page; the feed's shelf of the same name then adds nothing.
    bool haveMixes = false;
    {
        std::vector<std::string> ids;
        for (const auto &r : mixes) if (addCard(r)) ids.push_back(r.sourceRef);
        haveMixes = !ids.empty();
        row("ytm_mixes", "Миксы для вас", std::move(ids), false);
    }
    // A shelf of the feed. A shelf of songs (at least as many songs as cards) is one list; else its cards.
    std::vector<std::string> homeRow;
    std::set<std::string> keys;
    const auto feedShelf = [&](const Section &s) {
        if (g_shuttingDown) return;
        const std::string title = umpgw::ytmShelfTitleRu(s.title.empty() ? std::string("YouTube Music") : s.title);
        std::string slug = umpgw::ytmSlug(s.title);
        for (int i = 2; keys.count(slug); ++i) slug = umpgw::ytmSlug(s.title) + "_" + std::to_string(i);
        keys.insert(slug);
        if (!s.songs.empty() && s.songs.size() >= s.cards.size()) {
            const std::string ref = ump::YouTubeMusicAdapter::gatewayListRef(slug);
            addList(ref, title, artistsOf(s.songs), s.songs);
            row("ytm_home_" + slug, title, {ref}, true);
            return;
        }
        std::vector<std::string> ids;
        for (const auto &c : s.cards) {
            if (static_cast<int>(ids.size()) >= kYtmShelfCards) break;
            if (addCard(c)) ids.push_back(c.sourceRef);
        }
        for (const auto &id : ids)
            if (static_cast<int>(homeRow.size()) < kYtmHomeRowCap
                && std::find(homeRow.begin(), homeRow.end(), id) == homeRow.end()) homeRow.push_back(id);
        row("ytm_home_" + slug, title, std::move(ids), false);
    };
    // The account's own shelves of the feed first, in kYtmFirst's order.
    std::vector<bool> done(sections.size(), false);
    if (haveMixes)
        for (std::size_t i = 0; i < sections.size(); ++i) if (sections[i].title == "Mixed for you") done[i] = true;
    for (const char *want : kYtmFirst)
        for (std::size_t i = 0; i < sections.size(); ++i)
            if (!done[i] && sections[i].title == want) { done[i] = true; feedShelf(sections[i]); }
    // «Радио»: seeded by the liked songs, else by the first shelf of songs the feed has.
    {
        std::vector<Track> seeds = liked;
        if (seeds.empty())
            for (const auto &s : sections) if (!s.songs.empty()) { seeds = s.songs; break; }
        std::vector<std::string> ids;
        for (const auto &seed : seeds) {
            if (static_cast<int>(ids.size()) >= kYtmRadioCards || g_shuttingDown) break;
            const std::string ref = ump::YouTubeMusicAdapter::radioRef(seed.videoId);
            auto t = ytm.tracks(ref);
            if (!t || t->empty()) { if (!t) note("radio", t.error()); continue; }
            addList(ref, seed.title, "Радио · " + (seed.artist.empty() ? std::string("YouTube Music") : seed.artist), *t);
            ids.push_back(ref);
        }
        row("ytm_radio", "Радио", std::move(ids), false);
    }
    // The rest of the feed, in its order.
    for (std::size_t i = 0; i < sections.size(); ++i)
        if (!done[i]) feedShelf(sections[i]);
    // «История YouTube Music»
    addList(ump::YouTubeMusicAdapter::kHistoryRef, "Недавно в YouTube Music", artistsOf(history), history);
    if (!history.empty()) row("ytm_history", "История YouTube Music", {ump::YouTubeMusicAdapter::kHistoryRef}, true);

    // The Home tab's «YouTube Music» row: the feed's cards; without any, the account's own lists.
    if (homeRow.empty())
        for (const auto &r : out.musicRows)
            for (const auto &id : r.items)
                if (static_cast<int>(homeRow.size()) < kYtmHomeRowCap
                    && std::find(homeRow.begin(), homeRow.end(), id) == homeRow.end()) homeRow.push_back(id);
    out.order = std::move(homeRow);
    if (g_shuttingDown) { err = "shutting down"; return umpgw::YtmShelf{}; }
    if (out.musicRows.empty()) {
        err = "the account gave nothing to show";
        for (const auto &p : problems) err += "; " + p;
    } else if (!problems.empty()) {
        std::string s;
        for (const auto &p : problems) s += (s.empty() ? "" : "; ") + p;
        std::cout << "YouTube Music (signed in): some shelves did not come back - " << s << std::endl;
    }
    return out;
}

// The YouTube Music shelf alone, built the way buildUmediaCatalog builds it (same cap, same cards) minus
// the build's IMDb wiring, which never fires for these cards anyway: the home feed carries no year, and
// both the rating lookup and the chart cross-ref need one. InnerTube only, never umedia. Empty `order`
// = nothing to show, and `err` says why. Signed in, it is the account's shelves (fetchYtMusicPersonal).
umpgw::YtmShelf fetchYtMusicShelf(ump::YouTubeMusicAdapter &ytm, std::string &err) {
    if (ytm.signedIn()) return fetchYtMusicPersonal(ytm, err);
    umpgw::YtmShelf out;
    auto list = ytm.homeTitles(kYtmShelfCap);
    if (!list) { err = std::string("home feed: ") + sourceErrorStr(list.error()); return out; }
    for (const auto &r : *list) {
        if (g_shuttingDown) { err = "shutting down"; return umpgw::YtmShelf{}; }   // one browse call per card
        ProjectedCard c = projectServerCard(r, "ytmusic", "YouTube Music",
                                            [&](const std::string &ref) { return ytmTrackTuples(ytm, ref); });
        out.titles[r.sourceRef] = std::move(c.title);
        if (!c.episodes.is_null()) out.episodes[r.sourceRef] = std::move(c.episodes);
        out.order.push_back(r.sourceRef);
    }
    if (out.order.empty()) err = "the home feed listed no albums or playlists";
    return out;
}

json buildUmediaCatalog(ump::UmediaAdapter &ad,
                        ump::JellyfinAdapter &jelly, ump::JellyfinAdapter &emby,
                        ump::PlexAdapter &plex, ump::XtreamAdapter &xtream, ump::Tmdb &tmdb,
                        ump::SubsonicAdapter &subsonic, ump::WebDavAdapter &webdav,
                        ump::AudiobookshelfAdapter &abs, ump::YouTubeMusicAdapter &ytmusic,
                        ump::IHttpClient &http,
                        const ump::ImdbData &imdb,
                        std::map<std::string, std::string> &idToRef,
                        std::map<std::string, std::vector<std::string>> &offers,
                        const std::string &localDir,
                        const umpgw::EpisodeMetaStore &epMeta, const umpgw::TconstResolver &resolver,
                        const umpgw::CatalogFacts &facts,
                        umpgw::UmediaMovieMemo *movieMemo = nullptr,
                        const umpgw::LocalInventory *inventory = nullptr,
                        int cap = 30) {
    json titles = json::object();
    json items = json::array();
    // Whether to contact the live Umedia provider at all. Default on. UMP_UMEDIA_SOURCE=0 keeps the
    // catalog IMDb-first from offline data + personal servers (Jellyfin/Plex/local/...) with NO network
    // call to umedia.click — used by the deterministic server integration tests, and by users who run
    // the gateway purely on their own libraries. Umedia is just one interchangeable source, not required.
    const bool umediaSrc = [] {
        const char *e = std::getenv("UMP_UMEDIA_SOURCE");
        return !e || std::string(e) != "0";
    }();
    // IMDb wiring: enrich() stamps a real IMDb rating onto a title we can match; availIndex maps
    // normKey(title)|year (localized AND original title) -> our catalog id, so the IMDb-chart rows
    // can tell which entries we already have a playable source for (cross-reference, no network).
    std::unordered_map<std::string, std::string> availIndex;
    auto addAvail = [&](const std::string &t1, const std::string &t2, int year, const std::string &id) {
        if (year <= 0) return;
        // insert-if-absent: films are registered before serials before torr, so on a normKey|year
        // collision the first (higher-priority) source wins instead of being silently overwritten.
        availIndex.try_emplace(ump::ImdbData::normKey(t1) + "|" + std::to_string(year), id);
        if (!t2.empty()) availIndex.try_emplace(ump::ImdbData::normKey(t2) + "|" + std::to_string(year), id);
    };
    auto enrich = [&](json &t, const std::string &title, const std::string &orig, int year) {
        if (auto r = imdb.lookup(title, orig, year)) {
            t["imdb"] = r->rating;
            t["imdbVotes"] = r->votes;
            if (!r->tconst.empty()) t["imdbId"] = r->tconst;   // identity = IMDb tconst (for canonical merge)
        }
    };
    // Stamp the richer .nfo fields (#9/#43) onto a local title: original title, tagline, director,
    // studio, cast. Each only set when present, so the field is simply absent for files without a .nfo
    // (the client treats missing == nothing to show). Cast is capped at the parser's 30.
    auto applyNfoMeta = [&](json &t, const ump::NfoMeta &nfo, const std::string &disp) {
        if (!nfo.originalTitle.empty() && nfo.originalTitle != disp) t["origTitle"] = nfo.originalTitle;
        if (!nfo.tagline.empty())  t["tagline"]  = nfo.tagline;
        if (!nfo.director.empty()) t["director"] = nfo.director;
        if (!nfo.studio.empty())   t["studio"]   = nfo.studio;
        if (!nfo.actors.empty()) {
            json cast = json::array();
            for (const auto &a : nfo.actors) cast.push_back(a);
            t["cast"] = cast;
        }
    };
    // Manual fix-match overrides (#31): {key -> tconst} where key is the title's stable ref (a local
    // relpath / umedia sourceRef) OR its catalog id (for items without an idToRef entry, e.g. local
    // series). Loaded once per build from match_override.json next to the catalog cache; written by
    // POST /api/library/match. Lets the owner correct a wrong IMDb match that fuzzy title+year picked.
    std::map<std::string, std::string> matchOverride;
    {
        std::ifstream f((gwCacheRoot() / "match_override.json").string(), std::ios::binary);
        if (f) { json j = json::parse(f, nullptr, false);
                 if (j.is_object()) for (auto &[k, v] : j.items()) if (v.is_string()) matchOverride[k] = v.get<std::string>(); }
    }
    // Apply an override (if any) for this title: a tconst keyed by `id` or by its stable `ref` wins over
    // whatever enrich() guessed — set the identity + the exact rating. Returns true when one applied.
    auto applyMatch = [&](json &t, const std::string &id, const std::string &ref) -> bool {
        auto it = matchOverride.find(id);
        if (it == matchOverride.end() && !ref.empty()) it = matchOverride.find(ref);
        if (it == matchOverride.end() || it->second.empty()) return false;
        const std::string &tc = it->second;
        t["imdbId"] = tc;
        if (auto r = imdb.ratingByTconst(tc)) { t["imdb"] = r->rating; t["imdbVotes"] = r->votes; }
        return true;
    };
    // Quality label + a default-preference rank (1080p preferred — smooth over the CDN; 4K last).
    auto qualityOf = [](const std::string &ref) -> std::pair<std::string, int> {
        if (ref.find("2160p") != std::string::npos || ref.find("UHD") != std::string::npos) return {"4K", 1};
        if (ref.find("1080p") != std::string::npos) return {"1080p", 4};
        if (ref.find("720p") != std::string::npos)  return {"720p", 3};
        if (ref.find("480p") != std::string::npos)  return {"480p", 2};
        return {"", 3};
    };
    // Dedup key: case/space-folded title + year. Umedia lists the same film in several qualities;
    // we collapse those into one card whose default plays the best (<=1080p) and whose `qualities`
    // list lets the player switch (each variant has its own resolvable id umedia_N__qK).
    auto dedupKey = [](const std::string &title, int year) {
        std::string k;
        for (unsigned char c : title) if (!std::isspace(c)) k += static_cast<char>(std::tolower(c));
        return k + "|" + std::to_string(year);
    };

    auto res = umediaSrc
        ? ad.browse("http://umedia.click/modules/tv/films.php?filmCollection=250best")
        : ump::Result<std::vector<ump::SearchResult>>(std::vector<ump::SearchResult>{});
    std::map<std::string, std::string> filmKeyToId;
    std::map<std::string, int> filmKeyRank;
    if (res) {
        int n = 0;
        for (const auto &r : *res) {
            if (!r.isPlayable) continue;       // movies = direct streams
            const int yr = r.year ? *r.year : 0;
            const std::string key = dedupKey(r.rawTitle, yr);
            const auto [qlabel, qrank] = qualityOf(r.sourceRef);

            if (auto it = filmKeyToId.find(key); it != filmKeyToId.end()) {
                // Duplicate film at another quality — add a switchable variant.
                const std::string baseId = it->second;
                const std::string qid = baseId + "__q" + std::to_string(titles[baseId]["qualities"].size());
                idToRef[qid] = r.sourceRef;
                titles[baseId]["qualities"].push_back(json{{"label", qlabel.empty() ? "вариант" : qlabel}, {"id", qid}});
                if (qrank > filmKeyRank[key]) {           // promote default to the better quality
                    filmKeyRank[key] = qrank;
                    idToRef[baseId] = r.sourceRef;
                    titles[baseId]["quality"] = qlabel;
                }
                continue;
            }
            if (n >= cap) continue;                       // cap counts UNIQUE films only

            const std::string id = "umedia_" + std::to_string(n);
            const std::string qid = id + "__q0";
            idToRef[id] = r.sourceRef;                     // default
            idToRef[qid] = r.sourceRef;
            filmKeyToId[key] = id;
            filmKeyRank[key] = qrank;
            const Grad g = gradientFor(r.rawTitle);
            json t;
            t["id"] = id;
            t["title"] = r.rawTitle;
            t["type"] = "movie";
            t["source"] = "umedia";
            t["dub"] = "umedia";
            t["year"] = yr;
            t["seasons"] = 0;
            t["tmdb"] = 0.0;
            t["imdb"] = 0.0;
            t["age"] = "";   // #19: umedia exposes no rating — "" = unrated (don't fake a "16+" that mis-gates)
            t["quality"] = qlabel;
            t["qualities"] = json::array({json{{"label", qlabel.empty() ? "исходное" : qlabel}, {"id", qid}}});
            t["runtime"] = r.runtimeMin ? (std::to_string(*r.runtimeMin) + " мин") : std::string();
            json genres = json::array();
            if (r.genresCsv) for (const auto &g2 : splitCsv(*r.genresCsv)) genres.push_back(g2);
            t["genres"] = genres;
            std::string desc;
            if (r.country) desc = *r.country;
            if (r.genresCsv) { if (!desc.empty()) desc += " · "; desc += *r.genresCsv; }
            if (desc.empty()) desc = "Фильм из каталога Umedia.";
            t["desc"] = desc;
            t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga;
            if (r.posterUrl) t["poster"] = proxiedPoster(*r.posterUrl);
            t["available"] = true;
            const std::string orig = r.origTitle.value_or(std::string());
            if (!orig.empty() && orig != r.rawTitle) t["origTitle"] = orig;   // #43
            enrich(t, r.rawTitle, orig, yr);
            applyMatch(t, id, r.sourceRef);   // #31: owner-pinned tconst wins over the fuzzy match
            addAvail(r.rawTitle, orig, yr, id);
            titles[id] = t;
            items.push_back(id);
            ++n;
        }
    }
    // --- serials: browse several genres, take a few from each, project with episode lists -------
    // Each serial node (serials.php?cat_id=N) is a browsable subtree; its playable children are the
    // episodes. We fetch a handful per genre (bounded startup) with their episodes; playback walks
    // the live tree via getOffers(serialRef, season, episode), so we only store the node ref in
    // idToRef. Previously this only ever browsed genre=criminal, so umedia series in every other
    // genre (comedy, drama, fantasy, melodrama, ...) could never appear on the home screen even
    // though they are live and playable — widen to a small spread of genres instead of one.
    // Extended again with action/adventure/history/family/fantastic: spot-validated end-to-end
    // (real, non-empty, correctly-parsed episode listings resolving through /api/umedia/series)
    // before landing here. kSerialCap raised proportionally (3/genre, same as before) so per-genre
    // depth and startup cost per genre stay unchanged — only the genre spread grows.
    // Extended again with war/triller: measured real payload sizes (180KB/26 series, 3.08MB/447
    // series) and confirmed both parse fast and resolve correctly end-to-end; the ~10MB figure that
    // previously made these look risky was a red herring — it came from probing invalid genre slugs
    // (umedia.click silently falls back to dumping its whole unfiltered catalog for unknown genre=
    // values), not from war or triller themselves.
    // Extended again with animation/realtv/documental: these buckets aren't genres of the norussian
    // catalog, they're separate top-level searchCat values (mirrors crawlSeriesIdx's own reference
    // pattern), so each bucket carries its query shape instead of assuming genre=.
    // Extended again with biography: measured as a real, sizeable bucket (380KB/56 unique series,
    // spot-resolved into real multi-season episode trees) — comparable to existing buckets like
    // family/war. genre=music was also measured (13.6KB/2 titles) and left out as degenerate.
    json episodes = json::object();
    json serialItems = json::array();
    {
        struct SerialBucket { const char *label; bool isSearchCat; };
        static const SerialBucket kSerialBuckets[] = {
            { "criminal", false }, { "drama", false }, { "comedy", false }, { "fantasy", false },
            { "melodrama", false }, { "detective", false }, { "action", false }, { "adventure", false },
            { "history", false }, { "family", false }, { "fantastic", false }, { "war", false }, { "triller", false },
            { "biography", false },
            { "animation", true }, { "realtv", true }, { "documental", true }
        };
        std::unordered_set<std::string> seenSerialRefs;   // a series can be cross-listed under >1 genre bucket
        int sn = 0;
        const int kSerialCap = 51;   // total cap spread across buckets (17 buckets * 3/bucket, was 48 for 16)
        for (const auto &bucket : kSerialBuckets) {
            if (sn >= kSerialCap) break;
            const std::string url = bucket.isSearchCat
                ? std::string("http://umedia.click/modules/tv/serials.php?searchCat=") + bucket.label
                : std::string("http://umedia.click/modules/tv/serials.php?searchCat=norussian&genre=") + bucket.label;
            auto list = umediaSrc
                ? ad.browse(url)
                : ump::Result<std::vector<ump::SearchResult>>(std::vector<ump::SearchResult>{});
            if (!list) {
                // Surface a transient umedia failure at startup instead of silently rendering as
                // "genuinely nothing there" — a diagnostic trail beats a mystery empty genre bucket.
                if (umediaSrc)
                    std::cerr << "warning: umedia browse(genre=" << bucket.label << ") failed: "
                              << sourceErrorStr(list.error()) << std::endl;
                continue;
            }
            int perGenre = 0;
            for (const auto &r : *list) {
                if (sn >= kSerialCap || perGenre >= 3) break;   // spread the cap: at most 3 per genre
                if (!r.isBrowsable) continue;
                if (r.sourceRef.find("cat_id=") == std::string::npos) continue;   // skip search/letter helpers
                if (seenSerialRefs.count(r.sourceRef)) continue;   // already added by an earlier genre bucket
                auto eps = ad.browse(r.sourceRef);
                if (!eps) {
                    std::cerr << "warning: umedia browse(series=" << r.rawTitle << ", ref=" << r.sourceRef
                              << ") failed: " << sourceErrorStr(eps.error()) << std::endl;
                    continue;
                }
                json epArr = json::array();
                int en = 0;
                // See /api/umedia/series' extractEpisodes: collapse adjacent quality-variant duplicate
                // runs before the number-parsing passes below, so a re-uploaded/alternate-encode
                // sibling never shows up as its own fake episode in this startup preview listing.
                std::vector<const ump::SearchResult *> playable;
                for (const auto &ep : *eps) if (ep.isPlayable) playable.push_back(&ep);
                playable = collapseQualityVariantRuns(playable);
                std::vector<int> foundNums;   // every leadingNum() an explicit title owns, pre-scanned
                for (const auto *ep : playable)
                    if (const auto [p, found] = leadingNum(ep->rawTitle); found) foundNums.push_back(p);
                // A constant value across (almost) every episode means leadingNum() is reading the
                // digit-leading SHOW title (e.g. "1812", "2017"), not a real per-episode number —
                // ignore every parse for this season and fall back to raw position throughout.
                const bool constantMisread = looksLikeConstantMisread(foundNums);
                std::unordered_set<int> claimedEpNums;
                if (!constantMisread) for (int v : foundNums) claimedEpNums.insert(v);
                std::unordered_set<int> usedEpNums;
                for (const auto *ep : playable) {
                    if (en >= kMaxEpisodesPerSeason) break;
                    const auto [parsed, found] = leadingNum(ep->rawTitle);
                    const int num = (found && !constantMisread) ? parsed : nextFreeEpisodeNum(en + 1, claimedEpNums, usedEpNums);
                    usedEpNums.insert(num);
                    json e;
                    e["n"] = num;
                    e["title"] = ep->rawTitle;
                    e["dur"] = ep->runtimeMin ? (std::to_string(*ep->runtimeMin) + " мин") : std::string();
                    e["watched"] = false;
                    e["current"] = false;
                    e["progress"] = 0.0;
                    e["ga"] = (100 + en * 16) % 360;
                    if (ep->posterUrl) e["poster"] = proxiedPoster(*ep->posterUrl);
                    epArr.push_back(e);
                    ++en;
                }
                if (epArr.empty()) continue;   // no backfill needed: we keep scanning `list`, not just the first N
                seenSerialRefs.insert(r.sourceRef);
                const std::string id = "userial_" + std::to_string(sn);
                idToRef[id] = r.sourceRef;
                const Grad g = gradientFor(r.rawTitle);
                json t;
                t["id"] = id;
                t["title"] = r.rawTitle;
                t["type"] = "series";
                t["source"] = "umedia";
                t["dub"] = "umedia";
                t["year"] = r.year ? *r.year : 0;
                t["seasons"] = 1;
                t["tmdb"] = 0.0;
                t["imdb"] = 0.0;
                t["age"] = "";   // #19: umedia exposes no rating — "" = unrated (don't fake a "16+")
                t["runtime"] = std::string(std::to_string(en) + " серий");
                json genres = json::array();
                if (r.genresCsv) for (const auto &g2 : splitCsv(*r.genresCsv)) genres.push_back(g2);
                t["genres"] = genres;
                std::string desc;
                if (r.country) desc = *r.country;
                if (r.genresCsv) { if (!desc.empty()) desc += " · "; desc += *r.genresCsv; }
                if (desc.empty()) desc = "Сериал из каталога Umedia.";
                t["desc"] = desc;
                t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga;
                if (r.posterUrl) t["poster"] = proxiedPoster(*r.posterUrl);
                t["available"] = true;
                const int syear = r.year ? *r.year : 0;
                const std::string sorig = r.origTitle.value_or(std::string());
                if (!sorig.empty() && sorig != r.rawTitle) t["origTitle"] = sorig;   // #43
                enrich(t, r.rawTitle, sorig, syear);
                applyMatch(t, id, r.sourceRef);   // #31
                addAvail(r.rawTitle, sorig, syear, id);
                titles[id] = t;
                serialItems.push_back(id);
                episodes[id] = json{{"1", epArr}};
                ++sn;
                ++perGenre;
            }
        }
    }

    // (No TorrServer shelf any more: since 2026-10-23 torrents are not a playback source — TorrServer only
    // carries what the HDD downloader is fetching, see server/Wanted.h — and a half-downloaded release
    // listed as a playable card is exactly the experience that was removed.)

    // --- Personal media servers (Jellyfin / Plex): the user's own library, read live over the server's
    // documented API (no scraping). Movies become directly-playable cards; series get an episode tree
    // the title page walks; streams come straight from the user's server over the LAN. Each adapter is
    // disabled (and skipped) unless its URL/token env is set. One projection for both shapes — the
    // adapter already baked its id prefix into r.sourceRef (see projectServerCard).
    auto projectPersonalServer =
        [&](const ump::Result<std::vector<ump::SearchResult>> &listR, const std::string &sourceName,
            const std::string &descNoun,
            const std::function<std::vector<EpRow>(const std::string &)> &epsOf) -> json {
        json ids = json::array();
        if (!listR) return ids;
        for (const auto &r : *listR) {
            const std::string id = r.sourceRef;
            const int yr = r.year ? *r.year : 0;
            ProjectedCard c = projectServerCard(r, sourceName, descNoun, epsOf);
            json &t = c.title;
            bool rated = false;   // exact rating via the item's IMDb id when the server carries one
            if (r.imdbId) {
                t["imdbId"] = *r.imdbId;   // identity = tconst
                if (auto rt = imdb.ratingByTconst(*r.imdbId)) { t["imdb"] = rt->rating; t["imdbVotes"] = rt->votes; rated = true; }
            }
            if (!rated) enrich(t, r.rawTitle, std::string(), yr);
            applyMatch(t, id, r.sourceRef);   // #31: owner-pinned tconst overrides for personal-server items too
            addAvail(r.rawTitle, std::string(), yr, id);
            if (!c.episodes.is_null()) episodes[id] = std::move(c.episodes);
            titles[id] = std::move(t);
            ids.push_back(id);
        }
        return ids;
    };

    // #30: the five personal servers are independent network endpoints, so fetch their title lists
    // CONCURRENTLY (each adapter is a distinct object and HttplibHttpClient makes a fresh client per
    // call, so simultaneous GETs don't share mutable state). The PROJECTION below stays sequential —
    // it's the only part that writes the shared titles/idToRef maps — so no locking is needed. A
    // disabled adapter's future returns an empty list without touching the network.
    using SRListResult = ump::Result<std::vector<ump::SearchResult>>;
    auto fJelly = std::async(std::launch::async, [&] { return jelly.enabled()    ? jelly.listTitles(40)    : SRListResult(std::vector<ump::SearchResult>{}); });
    auto fEmby  = std::async(std::launch::async, [&] { return emby.enabled()     ? emby.listTitles(40)     : SRListResult(std::vector<ump::SearchResult>{}); });
    auto fPlex  = std::async(std::launch::async, [&] { return plex.enabled()     ? plex.listTitles(40)     : SRListResult(std::vector<ump::SearchResult>{}); });
    auto fXt    = std::async(std::launch::async, [&] { return xtream.enabled()   ? xtream.listTitles(40)   : SRListResult(std::vector<ump::SearchResult>{}); });
    auto fSub   = std::async(std::launch::async, [&] { return subsonic.enabled() ? subsonic.listTitles(40) : SRListResult(std::vector<ump::SearchResult>{}); });

    json jellyItems = jelly.enabled()
        ? projectPersonalServer(fJelly.get(), "jellyfin", "Jellyfin",
            [&](const std::string &ref) {
                std::vector<EpRow> v;
                if (auto e = jelly.episodes(ref)) for (const auto &ep : *e) v.emplace_back(ep.season, ep.number, ep.title);
                return v;
            })
        : json::array();
    // Emby speaks the same API as Jellyfin (same adapter, "emby_" id-prefix) — a second personal server.
    json embyItems = emby.enabled()
        ? projectPersonalServer(fEmby.get(), "emby", "Emby",
            [&](const std::string &ref) {
                std::vector<EpRow> v;
                if (auto e = emby.episodes(ref)) for (const auto &ep : *e) v.emplace_back(ep.season, ep.number, ep.title);
                return v;
            })
        : json::array();
    json plexItems = plex.enabled()
        ? projectPersonalServer(fPlex.get(), "plex", "Plex",
            [&](const std::string &ref) {
                std::vector<EpRow> v;
                if (auto e = plex.episodes(ref)) for (const auto &ep : *e) v.emplace_back(ep.season, ep.number, ep.title);
                return v;
            })
        : json::array();
    // Xtream Codes IPTV (the user's own subscription): VOD movies + series, same projection shape.
    json xtreamItems = xtream.enabled()
        ? projectPersonalServer(fXt.get(), "xtream", "IPTV",
            [&](const std::string &ref) {
                std::vector<EpRow> v;
                if (auto e = xtream.episodes(ref)) for (const auto &ep : *e) v.emplace_back(ep.season, ep.number, ep.title);
                return v;
            })
        : json::array();
    // Subsonic/Navidrome networked music: albums = "series" cards, tracks = episodes (one season).
    json subsonicItems = subsonic.enabled()
        ? projectPersonalServer(fSub.get(), "subsonic", "Subsonic",
            [&](const std::string &ref) {
                std::vector<EpRow> v;
                if (auto t = subsonic.tracks(ref)) for (const auto &tr : *t) v.emplace_back(1, tr.number, tr.title);
                return v;
            })
        : json::array();
    // WebDAV file share (#21): each video file is a movie card (no episode tree → empty epsOf).
    json webdavItems = webdav.enabled()
        ? projectPersonalServer(webdav.listTitles(60), "webdav", "WebDAV",
            [](const std::string &) { return std::vector<EpRow>{}; })
        : json::array();
    // Audiobookshelf (#47): a book = a "series" card, its audio files = the episode/track list (one season).
    json absItems = abs.enabled()
        ? projectPersonalServer(abs.listTitles(40), "audiobookshelf", "Аудиокниги",
            [&](const std::string &ref) {
                std::vector<EpRow> v;
                if (auto t = abs.tracks(ref)) for (const auto &tr : *t) v.emplace_back(1, tr.number, tr.title);
                return v;
            })
        : json::array();

    // YouTube Music (InnerTube, docs/24): the home feed's albums & playlists become "series" cards and
    // their tracks the episode list — exactly like Subsonic. Metadata is parsed natively; the stream URL
    // is resolved per-play via the adapter's injected yt-dlp resolver. One browse call per card at build
    // time. The gateway also refetches this shelf on its own between builds (fetchYtMusicShelf), so a
    // change here has to suit that path too. Signed in, the account's shelves are fetched here and spliced
    // in at the very end — exactly as the refresh splices them, so a build and a refresh publish the same.
    const bool ytmSignedIn = ytmusic.enabled() && ytmusic.signedIn();
    json ytmItems = (ytmusic.enabled() && !ytmSignedIn)
        ? projectPersonalServer(ytmusic.homeTitles(kYtmShelfCap), "ytmusic", "YouTube Music",
            [&](const std::string &ref) { return ytmTrackTuples(ytmusic, ref); })
        : json::array();
    umpgw::YtmShelf ytmAccount;
    if (ytmSignedIn) {
        std::string err;
        ytmAccount = fetchYtMusicShelf(ytmusic, err);
        if (!err.empty()) std::cout << "YouTube Music (signed in): " << err << std::endl;
    }

    // --- Local music (UMP_MUSIC_DIR): albums become "series" cards, tracks the episode list. Played
    // over the LAN via the /music mount. Pure grouping by core/MusicLibrary. -------------------------
    json musicItems = json::array();
    if (const char *md = std::getenv("UMP_MUSIC_DIR"); md && *md) {
        std::error_code mec;
        if (std::filesystem::is_directory(md, mec)) {
            std::vector<std::string> rels;
            const std::string mdRoot = std::filesystem::path(md).string();
            try {
                for (auto &de : std::filesystem::recursive_directory_iterator(
                         md, std::filesystem::directory_options::skip_permission_denied)) {
                    if (rels.size() >= 2000) break;
                    std::error_code fec; if (!de.is_regular_file(fec) || fec) continue;
                    if (!ump::isAudioExt(de.path().extension().string())) continue;
                    // Not fs::relative: it fails on UNC paths in MinGW (see forEachLocalVideo).
                    std::string rel = ump::relUnderRoot(mdRoot, de.path().string());
                    if (!rel.empty()) rels.push_back(std::move(rel));
                }
            } catch (...) {}
            int an = 0;
            for (const auto &al : ump::groupMusic(rels)) {
                const std::string id = "music_album_" + std::to_string(an++);
                json arr = json::array();
                int n = 0;
                for (const auto &tr : al.tracks) {
                    ++n;
                    json e; e["n"] = n; e["title"] = tr.title.empty() ? tr.relpath : tr.title;
                    e["dur"] = std::string(); e["watched"] = false; e["current"] = false; e["progress"] = 0.0;
                    e["ga"] = (100 + n * 16) % 360;
                    arr.push_back(e);
                    idToRef[id + "|1|" + std::to_string(n)] = tr.relpath;   // /music/<rel>
                }
                const Grad g = gradientFor(id);
                json t;
                t["id"] = id; t["title"] = al.album.empty() ? id : al.album; t["type"] = "series";
                t["source"] = "music"; t["dub"] = "music"; t["year"] = al.year; t["seasons"] = 1;
                t["tmdb"] = 0.0; t["imdb"] = 0.0; t["age"] = ""; t["quality"] = ""; t["qualities"] = json::array();
                t["runtime"] = std::to_string(al.tracks.size()) + " треков";
                t["genres"] = json::array();
                t["desc"] = al.artist.empty() ? std::string("Альбом из вашей музыки.") : al.artist;
                t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga; t["available"] = true;
                titles[id] = t; episodes[id] = json{{"1", arr}}; musicItems.push_back(id);
            }
        }
    }

    // --- Podcasts (UMP_PODCASTS = comma-separated RSS URLs): each feed is a "series" of episodes whose
    // audio URL is played directly. Feed XML parsed by core/Podcasts. ---------------------------------
    json podcastItems = json::array();
    if (const char *pf = std::getenv("UMP_PODCASTS"); pf && *pf) {
        std::vector<std::string> urls; { std::string cur; for (char c : std::string(pf)) { if (c == ',') { if (!cur.empty()) urls.push_back(cur); cur.clear(); } else cur += c; } if (!cur.empty()) urls.push_back(cur); }
        int pn = 0;
        for (const auto &url : urls) {
            if (pn >= 20) break;
            auto resp = http.get(url, {});
            if (!resp || resp->status < 200 || resp->status >= 300) continue;
            ump::Podcast pod = ump::parsePodcastFeed(resp->body);
            if (pod.episodes.empty()) continue;
            const std::string id = "podcast_" + std::to_string(pn++);
            json arr = json::array();
            int n = 0;
            for (const auto &ep : pod.episodes) {
                if (n >= 300) break;
                ++n;
                json e; e["n"] = n; e["title"] = ep.title;
                e["dur"] = ep.durationSec > 0 ? (std::to_string(ep.durationSec / 60) + " мин") : std::string();
                e["watched"] = false; e["current"] = false; e["progress"] = 0.0; e["ga"] = (100 + n * 16) % 360;
                arr.push_back(e);
                idToRef[id + "|1|" + std::to_string(n)] = ep.audioUrl;   // full URL — played directly
            }
            const Grad g = gradientFor(id);
            json t;
            t["id"] = id; t["title"] = pod.title.empty() ? id : pod.title; t["type"] = "series";
            t["source"] = "podcast"; t["dub"] = "podcast"; t["year"] = 0; t["seasons"] = 1;
            t["tmdb"] = 0.0; t["imdb"] = 0.0; t["age"] = ""; t["quality"] = ""; t["qualities"] = json::array();
            t["runtime"] = std::to_string(pod.episodes.size()) + " эпизодов";
            t["genres"] = json::array();
            t["desc"] = pod.description.empty() ? std::string("Подкаст.") : pod.description;
            if (!pod.imageUrl.empty()) t["poster"] = proxiedPoster(pod.imageUrl);
            t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga; t["available"] = true;
            titles[id] = t; episodes[id] = json{{"1", arr}}; podcastItems.push_back(id);
        }
    }

    // --- DLNA / UPnP media server (UMP_DLNA_URL = ContentDirectory control URL): Browse the root + one
    // level of folders, expose each media item's direct <res> URL as a playable card. ----------------
    json dlnaItems = json::array();
    if (const char *du = std::getenv("UMP_DLNA_URL"); du && *du) {
        ump::DlnaClient cd(http, du);
        std::vector<ump::DlnaClient::Item> media;
        if (auto root = cd.browse("0")) {
            for (const auto &it : *root) if (!it.isContainer && !it.url.empty()) media.push_back(it);
            int cn = 0;
            for (const auto &it : *root) {
                if (media.size() >= 60 || cn >= 12) break;
                if (!it.isContainer) continue;
                ++cn;
                if (auto sub = cd.browse(it.id))
                    for (const auto &s : *sub) if (!s.isContainer && !s.url.empty()) media.push_back(s);
            }
        }
        int dn = 0;
        for (const auto &m : media) {
            if (dn >= 60) break;
            const std::string id = "dlna_" + std::to_string(dn++);
            idToRef[id] = m.url;                       // direct <res> URL, played via passthrough
            const Grad g = gradientFor(id);
            json t;
            t["id"] = id; t["title"] = m.title.empty() ? id : m.title; t["type"] = "movie";
            t["source"] = "dlna"; t["dub"] = "dlna"; t["year"] = 0; t["seasons"] = 0;
            t["tmdb"] = 0.0; t["imdb"] = 0.0; t["age"] = ""; t["quality"] = ""; t["qualities"] = json::array();
            t["runtime"] = std::string(); t["genres"] = json::array(); t["desc"] = "С медиасервера (DLNA).";
            t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga; t["available"] = true;
            titles[id] = t; dlnaItems.push_back(id);
        }
    }

    // --- Local media folder: the user's own files on this PC --------------------------------------
    // Files are classified by core/LocalMedia (unit-tested) into movies + TV series (Season folders /
    // SxxExx tags). Each is matched to its IMDb title (title+year -> tconst) so it joins "Сейчас
    // доступно" and the IMDb/genre rows with a real rating, AND lands in a dedicated "Мои файлы" row.
    // A sidecar image becomes the poster; everything is served over the LAN via the /local mount.
    json localItems = json::array();
    std::map<std::string, long long> localMtime;   // catalog id -> newest file mtime (for "Недавно добавленное")
    if (!localDir.empty() && inventory) {
        const auto &rels = inventory->paths;
        const auto &relMtime = inventory->modified;
        const ump::LocalScan scan = ump::groupLocalMedia(rels);

        // Movies
        for (const auto &mv : scan.movies) {
            const std::string id = "local_" + std::to_string(localItems.size());
            idToRef[id] = mv.relpath;                      // /api/streams -> /local/<rel>
            const std::filesystem::path mp(mv.relpath);
            const std::string dirRel = mp.has_parent_path() ? mp.parent_path().generic_string() : std::string();
            // A .nfo sidecar (if present) carries real metadata the filename can't — it wins over the
            // filename-derived title/year and adds plot, genres, and the exact IMDb id.
            const ump::NfoMeta nfo = loadNfoMeta(localDir, dirRel, mp.stem().string(), /*series=*/false);
            std::string disp = !nfo.title.empty() ? nfo.title : (mv.title.empty() ? mv.relpath : mv.title);
            const int year = nfo.year > 0 ? nfo.year : mv.year;
            const Grad g = gradientFor(mv.relpath);
            json t;
            t["id"] = id; t["title"] = disp; t["type"] = "movie"; t["source"] = "local"; t["dub"] = "local";
            t["year"] = year; t["seasons"] = 0; t["tmdb"] = 0.0; t["imdb"] = 0.0; t["age"] = nfo.mpaa;   // content rating (#4 gate)
            t["quality"] = ""; t["qualities"] = json::array(); t["runtime"] = std::string();
            t["genres"] = json::array();
            t["desc"] = !nfo.plot.empty() ? nfo.plot : std::string("Локальный файл на этом ПК.");
            for (const auto &gn : nfo.genres) t["genres"].push_back(gn);
            applyNfoMeta(t, nfo, disp);   // #9/#43: cast, director, studio, tagline, original title
            t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga; t["available"] = true;
            std::string poster = findLocalPoster(localDir, dirRel, mp.stem().string());
            if (poster.empty() && !nfo.thumb.empty()) poster = resolveNfoThumb(localDir, dirRel, nfo.thumb);
            if (!poster.empty()) {
                t["poster"] = (poster.rfind("http", 0) == 0) ? proxiedPoster(poster)
                                                             : ("__IMGHOST__/local/" + urlEncodePath(poster));
            }
            // Exact rating via the .nfo's IMDb id first; fall back to the fuzzy title+year match.
            if (!nfo.imdbId.empty()) t["imdbId"] = nfo.imdbId;   // identity = tconst (authoritative from the .nfo)
            if (auto r = imdb.ratingByTconst(nfo.imdbId)) { t["imdb"] = r->rating; t["imdbVotes"] = r->votes; }
            else enrich(t, disp, std::string(), year);
            applyMatch(t, id, mv.relpath);   // #31: owner-pinned tconst overrides even the .nfo guess
            addAvail(disp, std::string(), year, id);
            titles[id] = t;
            localItems.push_back(id);
            if (auto it = relMtime.find(mv.relpath); it != relMtime.end()) localMtime[id] = it->second;
        }

        // TV series — mirror the umedia-serial shape: episodes[id]={"<season>":[...]}, seasons = key count.
        // Each episode's file is reachable at the composite ref "<id>|<s>|<e>" (resolved in /api/streams).
        int seriesN = 0;
        for (const auto &se : scan.series) {
            const std::string id = "local_series_" + std::to_string(seriesN++);
            // tvshow.nfo (if present) overrides the folder-derived title/year and adds plot + genres.
            const ump::NfoMeta nfo = loadNfoMeta(localDir, se.folder, std::string(), /*series=*/true);
            const std::string disp = !nfo.title.empty() ? nfo.title : (se.title.empty() ? id : se.title);
            const int year = nfo.year > 0 ? nfo.year : se.year;
            json epObj = json::object();
            bool haveMtime = false;
            long long newest = std::numeric_limits<long long>::min();
            for (const auto &ep : se.episodes) {
                const std::string sk = std::to_string(ep.season);
                if (!epObj.contains(sk)) epObj[sk] = json::array();
                json e;
                e["n"] = ep.episode; e["title"] = std::string(); e["dur"] = std::string();
                e["watched"] = false; e["current"] = false; e["progress"] = 0.0;
                e["ga"] = (100 + static_cast<int>(epObj[sk].size()) * 16) % 360;
                epObj[sk].push_back(e);
                idToRef[id + "|" + sk + "|" + std::to_string(ep.episode)] = ep.relpath;
                if (auto it = relMtime.find(ep.relpath); it != relMtime.end()) { newest = std::max(newest, it->second); haveMtime = true; }
            }
            const Grad g = gradientFor(id);
            json t;
            t["id"] = id; t["title"] = disp; t["type"] = "series"; t["source"] = "local"; t["dub"] = "local";
            t["year"] = year; t["seasons"] = static_cast<int>(epObj.size()); t["tmdb"] = 0.0; t["imdb"] = 0.0;
            t["age"] = nfo.mpaa; t["quality"] = ""; t["runtime"] = std::to_string(se.episodes.size()) + " серий";   // #4 gate
            t["genres"] = json::array();
            t["desc"] = !nfo.plot.empty() ? nfo.plot : std::string("Локальный сериал на этом ПК.");
            for (const auto &gn : nfo.genres) t["genres"].push_back(gn);
            applyNfoMeta(t, nfo, disp);   // #9/#43: cast, director, studio, tagline, original title
            t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga; t["available"] = true;
            std::string poster = findLocalPoster(localDir, se.folder, std::string());
            if (poster.empty() && !nfo.thumb.empty()) poster = resolveNfoThumb(localDir, se.folder, nfo.thumb);
            if (!poster.empty()) {
                t["poster"] = (poster.rfind("http", 0) == 0) ? proxiedPoster(poster)
                                                             : ("__IMGHOST__/local/" + urlEncodePath(poster));
            }
            // Exact rating via the .nfo's IMDb id first; fall back to the fuzzy title+year match.
            if (!nfo.imdbId.empty()) t["imdbId"] = nfo.imdbId;   // identity = tconst (authoritative; enables cross-source merge)
            if (auto r = imdb.ratingByTconst(nfo.imdbId)) { t["imdb"] = r->rating; t["imdbVotes"] = r->votes; }
            else enrich(t, disp, std::string(), year);
            applyMatch(t, id, se.folder);   // #31
            addAvail(disp, std::string(), year, id);
            titles[id] = t;
            episodes[id] = epObj;
            localItems.push_back(id);
            if (haveMtime) localMtime[id] = newest;
        }
    }

    // --- IMDb chart rows (discovery) -------------------------------------------------------------
    // For each IMDb chart entry: reuse our card if we already have a source (cross-reference, no
    // network); otherwise create an IMDb-sourced card and, for a bounded number of top movies, try
    // a live umedia search to make it playable. Unresolved entries stay available:false (the client
    // shows them dimmed with a "no source" tag). Movies resolve to a direct stream; series resolve to
    // a serial node whose season/episode tree getOffers() walks on play (season 1's episodes are
    // pre-listed for the title page; deeper seasons fall back to client placeholders but still play).
    // --- Canonical IMDb identity ------------------------------------------------------------------
    // Collapse same-tconst cards from different sources into ONE card keyed by the tconst
    // (id "imdb_<tconst>") with an offers[] list of the backing sources. Identity is the IMDb title, not
    // the source id — so the same film/series from umedia + your Plex is one card, and /api/streams
    // resolves it via the best offer (offers map). This is also what makes cross-source/cross-device
    // "continue" work: progress keys on the canonical id, which is identical regardless of which source
    // actually plays the title. Movies and series are merged independently (a tconst is one or the other);
    // a series additionally relocates its episode tree to the canonical id, taken from the best offer so
    // the displayed seasons/episodes match the source /api/streams will resolve s/e against.
    {
        // A FILM on the HDD outranks umedia: it is on this PC (no CDN, no ban, no proxy), and it is there
        // because the owner picked that very release to download (server/Wanted.h). The personal servers
        // keep their place above the folder. A SERIES keeps umedia first — an HDD copy is often one season
        // of a show umedia has whole, and the best offer also decides which episode tree the page shows.
        auto srcRank = [](const std::string &s, const std::string &type) {
            if (s == "jellyfin") return 1; if (s == "emby") return 2; if (s == "plex") return 3;
            if (s == "local") return 4;
            if (s == "umedia") return type == "movie" ? 5 : 0;
            if (s == "xtream") return 6; if (s == "dlna") return 7;
            return 9;
        };
        std::map<std::string, std::string> redirect;   // member id -> canonical id
        auto mergeType = [&](const std::string &type) {
            std::map<std::string, std::vector<std::string>> byTc;
            std::vector<std::string> tcOrder;
            for (auto &[id, t] : titles.items()) {
                if (!t.is_object() || t.value("type", std::string()) != type) continue;
                const std::string tc = t.value("imdbId", std::string());
                if (tc.empty()) continue;
                if (byTc.find(tc) == byTc.end()) tcOrder.push_back(tc);
                byTc[tc].push_back(id);
            }
            for (const auto &tc : tcOrder) {
                auto &members = byTc[tc];
                std::stable_sort(members.begin(), members.end(), [&](const std::string &a, const std::string &b) {
                    // A clearly-higher KNOWN quality tier wins across sources (I15: a 1080p Plex beats a
                    // 480p Jellyfin); ties fall back to source priority (srcRank). "direct"/unlabeled ==
                    // good tier, so a Jellyfin direct stream — or a file on the HDD — is never demoted
                    // below a labeled sub-1080p variant.
                    const int qa = ump::offerQualityTier(titles[a].value("quality", std::string()));
                    const int qb = ump::offerQualityTier(titles[b].value("quality", std::string()));
                    if (qa != qb) return qa > qb;
                    return srcRank(titles[a].value("source", std::string()), type)
                         < srcRank(titles[b].value("source", std::string()), type);
                });
                const std::string canon = "imdb_" + tc;
                json base = titles[members.front()];   // best (highest-priority source) as the base card
                for (const auto &m : members) {         // fill gaps from any member
                    const json &mt = titles[m];
                    if ((!base.contains("poster") || base.value("poster", std::string()).empty()) && mt.contains("poster")) base["poster"] = mt["poster"];
                    if (base.value("desc", std::string()).empty() && !mt.value("desc", std::string()).empty()) base["desc"] = mt["desc"];
                    if ((!base.contains("genres") || base["genres"].empty()) && mt.contains("genres") && !mt["genres"].empty()) base["genres"] = mt["genres"];
                    if (base.value("imdb", 0.0) <= 0.0 && mt.value("imdb", 0.0) > 0.0) { base["imdb"] = mt["imdb"]; base["imdbVotes"] = mt.value("imdbVotes", 0); }
                }
                base["id"] = canon;
                base["imdbId"] = tc;
                base["available"] = true;
                json offerArr = json::array();
                std::vector<std::string> offerIds;
                for (const auto &m : members) {
                    offerArr.push_back(json{{"source", titles[m].value("source", std::string())}, {"id", m},
                                           {"quality", titles[m].value("quality", std::string())},
                                           {"dub", titles[m].value("dub", std::string())}});
                    offerIds.push_back(m);
                    redirect[m] = canon;
                }
                base["offers"] = offerArr;
                base["source"] = members.size() > 1 ? std::string("multi") : titles[members.front()].value("source", std::string());

                // Series: relocate the episode tree to the canonical id, taken from the best offer that
                // actually has one (members are best-first, so this is normally members.front() — the same
                // source /api/streams rewrites to, keeping displayed episode numbers and resolution aligned).
                if (type == "series") {
                    json epTree;
                    for (const auto &m : members) {
                        if (episodes.contains(m) && episodes[m].is_object() && !episodes[m].empty()) { epTree = episodes[m]; break; }
                    }
                    for (const auto &m : members) episodes.erase(m);
                    if (epTree.is_object() && !epTree.empty()) { episodes[canon] = epTree; base["seasons"] = (int)epTree.size(); }
                }

                for (const auto &m : members) if (m != canon) titles.erase(m);
                titles[canon] = base;
                offers[canon] = offerIds;
            }
        };
        mergeType("movie");
        mergeType("series");

        // Remap references from member ids to their canonical id: the chart cross-reference index and the
        // per-source item vectors (idToRef stays — offer resolution dispatches on the source id).
        for (auto &[k, v] : availIndex) { auto it = redirect.find(v); if (it != redirect.end()) v = it->second; }
        auto remapVec = [&](json &vec) {
            json out = json::array(); std::set<std::string> seen;
            for (auto &e : vec) {
                std::string id = e.get<std::string>();
                if (auto it = redirect.find(id); it != redirect.end()) id = it->second;
                if (seen.insert(id).second) out.push_back(id);
            }
            vec = out;
        };
        remapVec(items); remapVec(jellyItems); remapVec(embyItems); remapVec(plexItems);
        remapVec(xtreamItems); remapVec(localItems); remapVec(dlnaItems); remapVec(serialItems);
        // «Недавно добавленное» is keyed by the local ids too — a merged one would name a card that no
        // longer exists (the newest mtime of the members wins).
        {
            std::map<std::string, long long> remapped;
            for (const auto &[id, t] : localMtime) {
                auto it = redirect.find(id);
                const std::string key = it != redirect.end() ? it->second : id;
                auto [pos, fresh] = remapped.emplace(key, t);
                if (!fresh) pos->second = std::max(pos->second, t);
            }
            localMtime.swap(remapped);
        }
    }

    json imdbRows = json::array();
    std::vector<std::string> resolvedAvail;   // imdb_<tconst> titles made playable by live resolution
    {
        const int DISPLAY = 40;             // cap posters per chart row (the client builds them all)
        int resolveBudget = 10;             // bounded live umedia searches for unavailable movies
        if (const char *rb = std::getenv("UMP_IMDB_RESOLVE")) {
            try { resolveBudget = std::stoi(rb); } catch (...) {}
        }
        if (resolveBudget < 0) resolveBudget = 0;
        if (resolveBudget > 50) resolveBudget = 50;   // each unit is a blocking umedia search at startup
        int seriesBudget = 8;               // bounded live searches for unavailable series (each = a few fetches)
        if (const char *rb = std::getenv("UMP_IMDB_RESOLVE_SERIES")) {
            try { seriesBudget = std::stoi(rb); } catch (...) {}
        }
        if (seriesBudget < 0) seriesBudget = 0;
        if (seriesBudget > 30) seriesBudget = 30;
        if (!umediaSrc) { resolveBudget = 0; seriesBudget = 0; }   // both resolve via umedia search — skip
        auto findAvail = [&](const ump::ImdbChartItem &ci) -> std::string {
            if (ci.year <= 0) return {};
            const std::string nt = ump::ImdbData::normKey(ci.title);
            const std::string no = ump::ImdbData::normKey(ci.orig);
            for (int dy : {0, -1, 1}) {
                if (auto it = availIndex.find(nt + "|" + std::to_string(ci.year + dy)); it != availIndex.end()) return it->second;
                if (!no.empty())
                    if (auto it = availIndex.find(no + "|" + std::to_string(ci.year + dy)); it != availIndex.end()) return it->second;
            }
            return {};
        };
        // Circuit breaker around the LIVE umedia search. umedia.click's search.php goes unresponsive for
        // long stretches while its browse/XML endpoints keep answering normally — and every dead call
        // costs the client's full 30s read timeout. With both budgets spent at up to two queries each
        // that is ~18 MINUTES of a rebuild spent waiting on an endpoint that is plainly down, which is
        // why background rebuilds frequently never finished (and so never picked up new covers either).
        // After two consecutive network failures, stop asking and let the remaining budget lapse.
        // Covers don't suffer for it: the poster memo below restores whatever these lookups used to find.
        int searchFails = 0;
        bool searchDead = false;
        auto umSearch = [&](const std::string &q) -> std::optional<std::vector<ump::SearchResult>> {
            if (searchDead) return std::nullopt;
            auto res = ad.search(q, {});
            if (!res) {
                if (++searchFails >= 2) {
                    searchDead = true;
                    std::cerr << "warning: umedia live search unresponsive — skipping the remaining "
                                 "resolve budget for this build (cached covers are unaffected)" << std::endl;
                }
                return std::nullopt;
            }
            searchFails = 0;   // only CONSECUTIVE failures trip it; an odd miss is normal
            return *res;
        };
        // A chart film on umedia, as the umedia film matcher learned it (server/UmediaMatch.h).
        auto applyUmediaFilm = [&](json &t, const std::string &id, const umpgw::UmediaMovieMemo::Hit &h) {
            idToRef[id] = h.ref;
            t["source"] = "umedia";
            t["dub"] = "umedia";
            t["available"] = true;
            t["seasons"] = h.browsable ? 1 : 0;
            if (!h.poster.empty()) t["poster"] = proxiedPoster(h.poster);
        };
        auto resolveMovie = [&](const ump::ImdbChartItem &ci, json &t, const std::string &id) -> bool {
            // Russian title first (umedia's own names are Russian), then the original. Only a CONFIDENT
            // match counts (umpgw::pickUmediaMovie): the title — case, ё, punctuation folded — with a
            // compatible year. Years known and apart never match: remakes/adaptations share a title
            // («Аватар: Легенда об Аанге» is the 2005 cartoon AND the 2024 live action).
            for (const std::string &q : {ci.title, ci.orig}) {
                if (q.empty()) continue;
                auto res = umSearch(q);
                if (!res) continue;
                const int pick = umpgw::pickUmediaMovie(*res, {ci.title, ci.orig, ci.year});
                if (pick < 0) continue;
                const ump::SearchResult &r = (*res)[static_cast<size_t>(pick)];
                umpgw::UmediaMovieMemo::Hit h{ r.sourceRef, r.rawTitle, r.posterUrl.value_or(std::string()),
                                               r.year.value_or(0), r.isBrowsable };
                applyUmediaFilm(t, id, h);
                if (movieMemo) movieMemo->putHit(ci.tconst, h);
                return true;
            }
            return false;
        };
        // Series: find the serial node, then expose its tree. getOffers(serialRef, s, e) walks
        // seasons on play; we pre-list season 1 so the title page shows real episodes at once.
        auto resolveSeries = [&](const ump::ImdbChartItem &ci, json &t, const std::string &id) -> bool {
            const std::string nOrig  = ump::ImdbData::normKey(ci.orig);
            const std::string nTitle = ump::ImdbData::normKey(ci.title);
            auto extractEpisodes = [&](const std::vector<ump::SearchResult> &chans) {
                json arr = json::array();
                int en = 0;
                // See the /api/umedia/series extractEpisodes twin: collapse adjacent quality-variant
                // duplicate runs before the number-parsing passes below, so a season mixing real
                // episodes with a re-uploaded/alternate-encode sibling doesn't pre-populate a fake
                // extra episode on the title page.
                std::vector<const ump::SearchResult *> playable;
                for (const auto &ep : chans) if (ep.isPlayable) playable.push_back(&ep);
                playable = collapseQualityVariantRuns(playable);
                std::vector<int> foundNums;   // every leadingNum() an explicit title owns, pre-scanned
                for (const auto *ep : playable)
                    if (const auto [p, found] = leadingNum(ep->rawTitle); found) foundNums.push_back(p);
                // See looksLikeConstantMisread: a value repeated across (almost) every episode is the
                // show's own digit-leading title bleeding through, not a real per-episode number.
                const bool constantMisread = looksLikeConstantMisread(foundNums);
                std::unordered_set<int> claimedEpNums;
                if (!constantMisread) for (int v : foundNums) claimedEpNums.insert(v);
                std::unordered_set<int> usedEpNums;
                for (const auto *ep : playable) {
                    if (en >= kMaxEpisodesPerSeason) break;
                    const auto [parsed, found] = leadingNum(ep->rawTitle);
                    const int num = (found && !constantMisread) ? parsed : nextFreeEpisodeNum(en + 1, claimedEpNums, usedEpNums);
                    usedEpNums.insert(num);
                    json e;
                    e["n"] = num;
                    e["title"] = ep->rawTitle;
                    e["dur"] = ep->runtimeMin ? (std::to_string(*ep->runtimeMin) + " мин") : std::string();
                    e["watched"] = false; e["current"] = false; e["progress"] = 0.0;
                    e["ga"] = (100 + en * 16) % 360;
                    if (ep->posterUrl) e["poster"] = proxiedPoster(*ep->posterUrl);
                    arr.push_back(e);
                    ++en;
                }
                return arr;
            };
            for (const std::string &q : {ci.title, ci.orig}) {     // RU title first (umedia is a RU source)
                if (q.empty()) continue;
                auto res = umSearch(q);
                if (!res) continue;
                for (const auto &r : *res) {
                    if (!r.isBrowsable) continue;                  // a series is a browsable node
                    // Same known-years veto as resolveMovie: an exact-title match across DIFFERENT
                    // years is a remake/adaptation (2005 cartoon vs 2024 live action), not this title.
                    const std::string rn = ump::ImdbData::normKey(r.rawTitle);
                    if (r.year && ci.year && std::abs(*r.year - ci.year) > 1) continue;
                    const bool yearOk  = r.year && ci.year && std::abs(*r.year - ci.year) <= 1;
                    const bool titleOk = (!nOrig.empty() && rn == nOrig) || (!nTitle.empty() && rn == nTitle);
                    if (!yearOk && !titleOk) continue;
                    auto top = ad.browse(r.sourceRef);
                    if (!top) continue;
                    std::vector<const ump::SearchResult *> seasonNodes;
                    bool hasFlat = false;
                    for (const auto &c : *top) {
                        if (c.isPlayable) hasFlat = true;
                        else if (c.isBrowsable && c.sourceRef.find("season=") != std::string::npos)
                            seasonNodes.push_back(&c);
                    }
                    json epObj = json::object();
                    int seasonCount = 0;
                    if (!seasonNodes.empty()) {                    // multi-season: list season 1 now
                        seasonCount = static_cast<int>(seasonNodes.size());
                        // Match the node labeled season 1 (seasonLabelNumber; see its comment) rather
                        // than trusting umedia's own node ORDER — a gap in umedia's season listing
                        // (e.g. a missing "Season 1" node) would otherwise silently preload whatever
                        // season happens to sit first. Only fall back to the positional front() when
                        // nothing actually parsed a season number.
                        const ump::SearchResult *season1Node = nullptr;
                        for (const auto *c : seasonNodes)
                            if (seasonLabelNumber(c->rawTitle) == 1) { season1Node = c; break; }
                        if (!season1Node) season1Node = seasonNodes.front();
                        if (auto s1 = ad.browse(season1Node->sourceRef)) {
                            json arr = extractEpisodes(*s1);
                            if (!arr.empty()) epObj["1"] = arr;
                        }
                    } else if (hasFlat) {                          // flat: episodes directly under the node
                        seasonCount = 1;
                        json arr = extractEpisodes(*top);
                        if (!arr.empty()) epObj["1"] = arr;
                    }
                    if (seasonCount == 0) continue;                // not a real serial node
                    idToRef[id] = r.sourceRef;
                    t["source"] = "umedia";
                    t["dub"] = "umedia";
                    t["available"] = true;
                    t["seasons"] = seasonCount;
                    if (r.posterUrl) t["poster"] = proxiedPoster(*r.posterUrl);
                    if (!epObj.empty()) episodes[id] = epObj;
                    return true;
                }
            }
            return false;
        };

        // Cross-ref map for IMDb-chart SERIES: the umedia crawl index (the ~4.8k-series cache written by
        // crawlSeriesIdx / served by /api/umedia/lookup) keyed by normKey(title) AND normKey(origTitle)
        // -> its playable ref + already-proxied poster. resolveSeries above matches via the LIVE umedia
        // search, which is budget-limited (imdbResolveSeries) AND flaky (intermittent 502s) — so most
        // chart series that DO exist on umedia fell through to a coverless torznab/discovery card. This
        // OFFLINE map lets EVERY chart series borrow the umedia poster + become directly playable, with
        // no network and no TMDB/VPN. Empty on a first-ever cold run (cache not yet written) — converges
        // on the next rebuild once crawlSeriesIdx has cached the index.
        // One RU title can name SEVERAL umedia series (the 2005 «Аватар: Легенда об Аанге» cartoon AND
        // its 2024 Netflix live action) — keep every candidate per norm so the chart card can pick the
        // one whose YEAR matches its identity, instead of whatever crawl rank happened to come first.
        struct UmSeriesRef { std::string ref, poster; int year = 0; };
        std::unordered_map<std::string, std::vector<UmSeriesRef>> umSeriesByNorm;
        {
            std::ifstream f((gwCacheRoot() / "series_index.json").string(), std::ios::binary);
            if (f) {
                json arr = json::parse(f, nullptr, false);
                if (arr.is_array())
                    for (const auto &o : arr) {
                        if (!o.is_object()) continue;
                        const std::string ref = o.value("ref", std::string());
                        if (ref.empty()) continue;
                        UmSeriesRef v{ ref, o.value("poster", std::string()), o.value("year", 0) };
                        for (const char *k : { "title", "origTitle" }) {
                            const std::string nk = ump::ImdbData::normKey(o.value(k, std::string()));
                            if (nk.empty()) continue;
                            auto &vec = umSeriesByNorm[nk];
                            bool dup = false;
                            for (const auto &ex : vec) if (ex.ref == v.ref) { dup = true; break; }
                            if (!dup) vec.push_back(v);   // crawl-rank order preserved within a name
                        }
                    }
            }
        }

        // Mirror-backed cover map (works WITHOUT a VPN): tconst -> poster URL, pre-resolved offline by
        // tools/build_poster_map.py (Wikidata tconst->tmdb_id -> tmdb.cub.red poster_path -> imagetmdb.com
        // image). api.themoviedb.org is blocked here (even via the proxy), but that mirror chain is not.
        // Used below for any IMDb-chart card that has NO umedia poster — the gateway's /api/img proxy then
        // fetches imagetmdb.com over HTTP and caches it, so the client shows a real cover with no VPN.
        std::unordered_map<std::string, std::string> posterMap;
        {
            std::vector<std::string> cands;
            if (const char *pm = std::getenv("UMP_POSTER_MAP")) cands.push_back(pm);   // test/override hook
            cands.insert(cands.end(), { "data/poster_map.json", "../data/poster_map.json", "../../data/poster_map.json" });
            for (const auto &cand : cands) {
                std::ifstream f(cand, std::ios::binary);
                if (!f) continue;
                json m = json::parse(f, nullptr, false);
                if (m.is_object())
                    for (auto &[k, v] : m.items())
                        if (v.is_string() && !v.get<std::string>().empty()) posterMap.emplace(k, v.get<std::string>());
                break;
            }
        }

        for (const auto &chart : imdb.charts()) {
            json rowItems = json::array();
            int shown = 0;
            for (const auto &ci : chart.items) {
                if (shown >= DISPLAY) break;
                std::string availId = findAvail(ci);
                if (!availId.empty()) { rowItems.push_back(availId); ++shown; continue; }

                const std::string id = "imdb_" + ci.tconst;
                if (titles.contains(id) && titles[id].is_object()) {
                    // A card the merge already made for this tconst — a film on the HDD, say, whose card
                    // came from a file and its .nfo: the chart knows its genres and original title.
                    json &have = titles[id];
                    if ((!have.contains("genres") || !have["genres"].is_array() || have["genres"].empty()) && !ci.genres.empty()) {
                        json genres = json::array();
                        for (const auto &gg : ci.genres) genres.push_back(gg);
                        have["genres"] = genres;
                    }
                    if (!have.contains("origTitle") && !ci.orig.empty() && ci.orig != have.value("title", std::string()))
                        have["origTitle"] = ci.orig;
                }
                if (!titles.contains(id)) {
                    const std::string disp = !ci.title.empty() ? ci.title : ci.orig;
                    const Grad g = gradientFor(disp);
                    json t;
                    t["id"] = id;
                    t["title"] = disp;
                    t["type"] = ci.type;
                    t["imdbId"] = ci.tconst;   // identity = tconst (chart cards are tconst-keyed already)
                    t["source"] = "";
                    t["dub"] = "";
                    t["year"] = ci.year;
                    t["seasons"] = ci.type == "series" ? 1 : 0;
                    t["tmdb"] = 0.0;
                    t["imdb"] = ci.rating;
                    t["imdbVotes"] = ci.votes;
                    t["age"] = "";
                    t["quality"] = "";
                    t["runtime"] = std::string();
                    json genres = json::array();
                    for (const auto &gg : ci.genres) genres.push_back(gg);
                    t["genres"] = genres;
                    std::string desc = "Из чарта IMDb.";
                    if (!ci.orig.empty() && ci.orig != disp) desc += " Ориг.: " + ci.orig + ".";
                    t["desc"] = desc;
                    if (!ci.orig.empty() && ci.orig != disp) t["origTitle"] = ci.orig;   // #searchable original title
                    t["g0"] = g.g0; t["g1"] = g.g1; t["ga"] = g.ga;
                    t["available"] = false;
                    if (ci.type == "movie") {
                        // What the umedia film matcher already learned costs no request at all; the live
                        // budget is for films it has not looked at yet.
                        if (auto h = movieMemo ? movieMemo->hit(ci.tconst) : std::nullopt) applyUmediaFilm(t, id, *h);
                        else if (resolveBudget > 0 && !(movieMemo && movieMemo->recentMiss(ci.tconst, 14LL * 24 * 3600 * 1000))) {
                            --resolveBudget;
                            resolveMovie(ci, t, id);
                        }
                    } else if (ci.type == "series" && seriesBudget > 0) {
                        --seriesBudget;
                        resolveSeries(ci, t, id);
                    }
                    // If a chart SERIES is still unresolved (resolveSeries budget spent, or its live
                    // umedia search failed/flaked), cross-ref the offline umedia crawl index. A hit means
                    // it really is on umedia: borrow the poster AND make it directly umedia-playable
                    // (idToRef -> umedia ref, exactly like resolveSeries at ~line 1749) instead of a
                    // coverless torrent card. Budget-independent (a cheap in-memory lookup) so ALL chart
                    // series get a cover — and their episode thumbnails, which fall back to the show
                    // poster client-side, get one too. VPN/TMDB not required.
                    if (ci.type == "series" && !t.value("available", false)) {
                        // Year-compatible candidate only (both years known → within ±1): an exact-title
                        // crawl hit from a DIFFERENT year is a remake/adaptation sharing the RU name —
                        // binding the 2005 «Аватар: Легенда об Аанге» cartoon chart card to umedia's
                        // 2024 Netflix live action showed the wrong poster, seasons and episodes under
                        // the cartoon's identity (rating 9.3, Animation) — worse than no bind at all.
                        auto pickUm = [&](const std::string &key) -> const UmSeriesRef * {
                            auto uit = umSeriesByNorm.find(key);
                            if (uit == umSeriesByNorm.end()) return nullptr;
                            for (const auto &c : uit->second)
                                if (!c.year || !ci.year || std::abs(c.year - ci.year) <= 1) return &c;
                            return nullptr;
                        };
                        const UmSeriesRef *hit = pickUm(ump::ImdbData::normKey(ci.title));
                        if (!hit && !ci.orig.empty()) hit = pickUm(ump::ImdbData::normKey(ci.orig));
                        if (hit) {
                            if (!hit->poster.empty()) t["poster"] = hit->poster;
                            t["source"] = "umedia";
                            t["dub"] = "umedia";
                            t["available"] = true;
                            idToRef[id] = hit->ref;
                        }
                    }
                    if (t.value("available", false)) resolvedAvail.push_back(id);
                    // Still unresolved = no source: it stays available:false and the title page offers
                    // «В желаемое» (server/Wanted.h). Until 2026-10-23 such a card was marked playable
                    // "via torrent" and searched Torznab → TorrServer when pressed — 11-15 s of spinner on
                    // the TV and then, as often as not, a 404.
                    // Last-resort cover for a chart card with no umedia/resolved poster (movies AND the
                    // ~15 series genuinely not on umedia): the offline mirror map (Wikidata + tmdb.cub.red
                    // + imagetmdb.com), which works without a VPN. Proxied so /api/img caches the image.
                    if (!t.contains("poster") || !t["poster"].is_string() || t["poster"].get<std::string>().empty()) {
                        auto pit = posterMap.find(ci.tconst);
                        if (pit != posterMap.end()) t["poster"] = proxiedPoster(pit->second);
                    }
                    titles[id] = t;
                }
                rowItems.push_back(id);
                ++shown;
            }
            if (rowItems.empty()) continue;
            json row;
            row["key"] = chart.key;
            row["title"] = chart.title;
            row["items"] = rowItems;
            imdbRows.push_back(row);
        }
    }

    // --- TMDB art enrichment: fill posters/overviews for AVAILABLE titles that still have none (local
    // files, torrents, bare server items). Bounded network calls at build time (env UMP_TMDB_ENRICH);
    // only runs when a TMDB key is configured. ------------------------------------------------------
    facts.seriesIdentities(titles, episodes);
    if (tmdb.enabled()) {
        int budget = 25;
        if (const char *b = std::getenv("UMP_TMDB_ENRICH")) { try { budget = std::stoi(b); } catch (...) {} }
        for (auto &[id, t] : titles.items()) {
            if (budget <= 0) break;
            if (!t.is_object() || !t.value("available", false)) continue;
            const bool noPoster = !t.contains("poster") || !t["poster"].is_string() || t["poster"].get<std::string>().empty();
            const std::string desc = t.value("desc", std::string());
            const bool weakDesc = desc.empty() || desc.rfind("Локальный", 0) == 0 || desc.rfind("Public-domain", 0) == 0;
            if (!noPoster && !weakDesc) continue;
            const std::string title = t.value("title", std::string());
            const int year = t.value("year", 0);
            if (title.empty()) continue;
            const bool isTv = t.value("type", std::string()) == "series";
            // Exact /find by the tconst we already carry (no fuzzy mismatch); fall back to title+year
            // only when this title has no IMDb id (umedia/torr cards that enrich() couldn't match).
            const std::string tc = t.value("imdbId", std::string());
            auto art = !tc.empty() ? tmdb.byImdb(tc, isTv) : tmdb.art(title, year, isTv);
            --budget;
            if (!art || !art->any()) continue;
            if (art->tmdbId) t["tmdbId"] = art->tmdbId;   // cache for the episode-stills pass below
            if (noPoster && !art->posterUrl.empty()) t["poster"] = proxiedPoster(art->posterUrl);
            if (weakDesc && !art->overview.empty()) t["desc"] = art->overview;
            if (!art->backdropUrl.empty()) t["backdrop"] = proxiedPoster(art->backdropUrl);
        }
    }

    // --- TMDB per-episode preview stills: give each episode its own image instead of
    // repeating the show poster. Bounded by UMP_TMDB_EP_BUDGET (each series costs one
    // id-resolve when not already cached above, then one /tv/{id}/season/{n} per season).
    if (tmdb.enabled()) {
        int epBudget = 150;
        if (const char *b = std::getenv("UMP_TMDB_EP_BUDGET")) { try { epBudget = std::stoi(b); } catch (...) {} }
        for (auto &[id, t] : titles.items()) {
            if (epBudget <= 0) break;
            if (!t.is_object() || t.value("type", std::string()) != "series" || t.value("sourceEpisodeOrder",false)) continue;
            if (!episodes.contains(id) || !episodes[id].is_object() || episodes[id].empty()) continue;
            int showId = t.value("tmdbId", 0);
            if (showId == 0) {
                const std::string tc = t.value("imdbId", std::string());
                const std::string title = t.value("title", std::string());
                const int year = t.value("year", 0);
                if (title.empty() && tc.empty()) continue;
                auto art = !tc.empty() ? tmdb.byImdb(tc, true) : tmdb.art(title, year, true);
                --epBudget;
                if (!art || art->tmdbId == 0) continue;
                showId = art->tmdbId;
                t["tmdbId"] = showId;
            }
            for (auto &[seasonKey, epArr] : episodes[id].items()) {
                if (epBudget <= 0) break;
                if (!epArr.is_array() || epArr.empty()) continue;
                int seasonNo = 0;
                try { seasonNo = std::stoi(seasonKey); } catch (...) { continue; }
                auto ss = tmdb.seasonStills(showId, seasonNo);
                --epBudget;
                if (!ss || !ss->any()) continue;
                for (auto &ep : epArr) {
                    if (!ep.is_object() || !ep.contains("n") || !ep["n"].is_number_integer()) continue;
                    const int n = ep["n"].get<int>();
                    for (const auto &pr : ss->stills)
                        if (pr.first == n) { ep["still"] = proxiedPoster(pr.second); break; }
                }
            }
        }
    }

    // --- Episode metadata: RU names + unique still frames for every series episode we can name a
    // tconst for (its imdbId, or the resolver for the umedia/torrent cards enrich() left without one),
    // from the episode store — the offline seed data/episode_map.json plus whatever the relay has
    // filled in (umedia's own listings repeat the show poster per episode and label them "s01e01").
    // Reads only: the store is filled after the snapshot is published (see the episode-meta filler in
    // main), so a slow or dead relay never holds up a build. "__IMGHOST__" stays; /api/catalog
    // resolves it per request. -----------------------------------------------------------------------
    {
        json doc = json::object();
        doc["titles"] = std::move(titles);
        doc["episodes"] = std::move(episodes);
        const int touched = overlayCatalogEpisodes(doc, epMeta, resolver, idToRef);
        titles = std::move(doc["titles"]);
        episodes = std::move(doc["episodes"]);
        if (touched) std::cout << "Episode meta: overlaid on " << touched << " season listings" << std::endl;
    }

    // --- Durable poster memo: make cover coverage MONOTONIC ---------------------------------------
    // Every poster above comes from a BEST-EFFORT chain — umedia browse, a budget-limited live umedia
    // search (resolveMovie/resolveSeries), the offline crawl-index cross-ref, poster_map.json, TMDB —
    // and each build re-derives all of it from scratch. So a build that runs while umedia 502s, or with
    // a resolve budget spent, or with TMDB unreachable, yields a COVERLESS card for a title that had a
    // cover on the previous build — and writeSnapCache() then persists that regression over the good
    // cache. That is why covers "kept breaking" between launches despite having worked before: nothing
    // remembered what we had already learned.
    // Fix: remember every poster we ever resolved, keyed by an identity that survives rebuilds, and
    // re-attach it to any title that came back coverless. A build can now only ADD covers, never lose
    // them to a transient outage. Fresh data still wins — a resolved poster overwrites the memo entry.
    // Only REMOTE (proxied) posters are memoized: "__IMGHOST__/local/..." posters are derived from disk
    // deterministically and never fail from network flakiness, and memoizing one would resurrect a dead
    // link after the user deletes the file.
    {
        const std::string memoPath = (gwCacheRoot() / "poster_memo.json").string();
        // Catalog ids are index-based for some sources and shift between builds; key on something that
        // doesn't. A tconst is stable; otherwise fall back to the title's own content identity —
        // NAMESPACED by source+type, because "title|year" alone collides across unrelated works: a
        // DLNA item and an untagged music album both carry year 0 (1411 / 1334), and umedia sets year 0
        // whenever upstream has no parseable one. Without the namespace, a film «Дюна» (year 0) that
        // learned a poster would hand it to the user's untagged «Дюна» album, which — never having a
        // poster of its own to overwrite it — would keep it forever.
        auto memoKey = [](const std::string &id, const json &t) -> std::string {
            if (id.rfind("imdb_", 0) == 0) return id;
            const std::string tc = t.value("imdbId", std::string());
            if (!tc.empty()) return "imdb_" + tc;
            const std::string nk = ump::ImdbData::normKey(t.value("title", std::string()));
            if (nk.empty()) return {};
            return t.value("source", std::string()) + "|" + t.value("type", std::string()) + "|"
                 + nk + "|" + std::to_string(t.value("year", 0));
        };
        // Art fields worth remembering: both are fetched over the network and both regress the same way.
        static constexpr const char *kRemotePrefix = "__IMGHOST__/api/img?u=";
        static constexpr const char *kFields[] = { "poster", "backdrop" };
        // A runaway memo would be a slow leak across months of chart churn; ~200 bytes/entry makes this
        // cap a few MB worst case. Past it we stop LEARNING but still RESTORE — covers never regress.
        constexpr size_t kMemoMax = 50000;

        json memo = json::object();
        {
            std::ifstream f(memoPath, std::ios::binary);
            if (f) { json j = json::parse(f, nullptr, false); if (j.is_object()) memo = std::move(j); }
        }
        int restored = 0, learned = 0;
        for (auto &[id, t] : titles.items()) {
            if (!t.is_object()) continue;
            const std::string base = memoKey(id, t);
            if (base.empty()) continue;
            for (const char *field : kFields) {
                // "poster" keeps the bare key so memos written before backdrops were tracked still hit.
                const std::string key = (std::strcmp(field, "poster") == 0) ? base : (base + "#" + field);
                const std::string cur = (t.contains(field) && t[field].is_string())
                                            ? t[field].get<std::string>() : std::string();
                if (cur.rfind(kRemotePrefix, 0) == 0) {             // resolved this build — newest wins
                    auto it = memo.find(key);
                    if (it == memo.end()) {
                        if (memo.size() < kMemoMax) { memo[key] = cur; ++learned; }
                    } else if (!it->is_string() || it->get<std::string>() != cur) {
                        *it = cur; ++learned;
                    }
                } else if (cur.empty()) {                           // missing — restore last known good
                    auto it = memo.find(key);
                    if (it != memo.end() && it->is_string() && !it->get<std::string>().empty()) {
                        t[field] = it->get<std::string>();
                        ++restored;
                    }
                }
            }
        }
        if (learned) {
            // temp+rename so a crash mid-write can't leave a truncated memo — this file is the only
            // defense against a cover regression, and a corrupt one is worse than none. Close BEFORE
            // checking good(): the buffer is only flushed on close, and ofstream's destructor swallows
            // a flush failure — so testing good() while still open would report success for a write
            // that never reached the disk (e.g. a full volume, which the prewarm makes plausible) and
            // then rename the truncated file over the real memo.
            const std::string tmp = memoPath + ".tmp";
            std::ofstream f(tmp, std::ios::binary);
            f << memo.dump();
            f.close();
            std::error_code ec;
            if (f.good()) std::filesystem::rename(tmp, memoPath, ec);
            if (!f.good() || ec) {
                std::filesystem::remove(tmp, ec);
                std::cerr << "warning: could not write the poster memo — covers may regress on the "
                             "next build" << std::endl;
            }
        }
        std::cout << "Poster memo: " << memo.size() << " known"
                  << " (+" << learned << " learned, " << restored << " restored this build)" << std::endl;
    }

    // --- IMDB-first home: no per-source rows. Everything is an IMDb title; umedia/the HDD are just the
    // backing source. "Сейчас доступно" = the curated playable-now set (every title we resolved a
    // source for), sorted by IMDb rating; then the IMDb charts + genre rows. ------------------------
    std::vector<std::string> avail;
    for (const auto &v : items)        avail.push_back(v.get<std::string>());   // umedia films
    for (const auto &v : serialItems)  avail.push_back(v.get<std::string>());   // umedia serials
    for (const auto &v : jellyItems)   avail.push_back(v.get<std::string>());   // jellyfin server
    for (const auto &v : embyItems)    avail.push_back(v.get<std::string>());   // emby server
    for (const auto &v : plexItems)    avail.push_back(v.get<std::string>());   // plex server
    for (const auto &v : xtreamItems)  avail.push_back(v.get<std::string>());   // xtream IPTV (VOD)
    for (const auto &v : localItems)   avail.push_back(v.get<std::string>());   // local files
    for (const auto &v : webdavItems)  avail.push_back(v.get<std::string>());   // webdav file share (#21)
    for (const auto &v : subsonicItems) avail.push_back(v.get<std::string>());  // subsonic music server
    for (const auto &v : ytmItems)      avail.push_back(v.get<std::string>());  // YouTube Music cards
    for (const auto &v : musicItems)   avail.push_back(v.get<std::string>());   // local music albums
    for (const auto &v : podcastItems) avail.push_back(v.get<std::string>());   // podcast feeds
    for (const auto &v : dlnaItems)    avail.push_back(v.get<std::string>());   // dlna media server
    for (const auto &v : resolvedAvail) avail.push_back(v);                     // live-resolved IMDb
    {   // a canonical merged card lives in several source vectors (e.g. jelly + local) — show it once
        std::set<std::string> seen;
        std::vector<std::string> uniq;
        uniq.reserve(avail.size());
        for (auto &id : avail) if (seen.insert(id).second) uniq.push_back(id);
        avail.swap(uniq);
    }
    std::stable_sort(avail.begin(), avail.end(), [&](const std::string &a, const std::string &b) {
        return titles[a].value("imdb", 0.0) > titles[b].value("imdb", 0.0);
    });
    json availItems = json::array();
    for (size_t i = 0; i < avail.size() && i < 60; ++i) availItems.push_back(avail[i]);

    json availRow;
    availRow["key"] = "available";
    availRow["title"] = "Сейчас доступно";
    availRow["items"] = availItems;

    json homeRows = json::array();
    if (!localItems.empty()) {                               // the user's own files, always visible first
        json myRow;
        myRow["key"] = "myfiles";
        myRow["title"] = "На HDD";   // the local media folder — where «Желаемое» downloads land
        myRow["items"] = localItems;
        homeRows.push_back(myRow);
    }
    // "Недавно добавленное": local items ordered by newest file mtime. Only worth a separate row once
    // there are enough files that the ordering differs meaningfully from "Мои файлы".
    if (localMtime.size() >= 4) {
        std::vector<std::pair<std::string, long long>> byTime(localMtime.begin(), localMtime.end());
        std::sort(byTime.begin(), byTime.end(),
                  [](const auto &a, const auto &b) { return a.second > b.second; });
        json recent = json::array();
        for (size_t i = 0; i < byTime.size() && i < 12; ++i) recent.push_back(byTime[i].first);
        json recentRow;
        recentRow["key"] = "recent_local";
        recentRow["title"] = "Недавно добавленное";
        recentRow["items"] = recent;
        homeRows.push_back(recentRow);
    }
    if (!jellyItems.empty()) {                               // the user's Jellyfin library, its own shelf
        json jr;
        jr["key"] = "jellyfin";
        jr["title"] = "С вашего Jellyfin";
        jr["items"] = jellyItems;
        homeRows.push_back(jr);
    }
    if (!embyItems.empty()) {                                // the user's Emby library, its own shelf
        json er;
        er["key"] = "emby";
        er["title"] = "С вашего Emby";
        er["items"] = embyItems;
        homeRows.push_back(er);
    }
    if (!plexItems.empty()) {                                // the user's Plex library
        json pr;
        pr["key"] = "plex";
        pr["title"] = "С вашего Plex";
        pr["items"] = plexItems;
        homeRows.push_back(pr);
    }
    if (!xtreamItems.empty()) {                              // the user's IPTV (Xtream) VOD library
        json xr;
        xr["key"] = "xtream";
        xr["title"] = "IPTV (фильмы и сериалы)";
        xr["items"] = xtreamItems;
        homeRows.push_back(xr);
    }
    if (!webdavItems.empty()) {                              // WebDAV file share (#21)
        json wr; wr["key"] = "webdav"; wr["title"] = "Файлы (WebDAV)"; wr["items"] = webdavItems;
        homeRows.push_back(wr);
    }
    if (!absItems.empty()) {                                 // Audiobookshelf (#47)
        json ar; ar["key"] = "audiobookshelf"; ar["title"] = "Аудиокниги"; ar["items"] = absItems;
        homeRows.push_back(ar);
    }
    if (!subsonicItems.empty()) {                            // networked music server
        json sr; sr["key"] = "subsonic"; sr["title"] = "Музыка (сервер)"; sr["items"] = subsonicItems;
        homeRows.push_back(sr);
    }
    if (!ytmItems.empty()) {                                 // YouTube Music (InnerTube); the shelf refresh
        // re-inserts this row in the same place when a build came back without it (YtMusicShelf.h)
        json yr; yr["key"] = umpgw::kYtmRowKey; yr["title"] = umpgw::kYtmRowTitle; yr["items"] = ytmItems;
        homeRows.push_back(yr);
    }
    if (!musicItems.empty()) {                               // local music albums
        json mr; mr["key"] = "music"; mr["title"] = "Моя музыка"; mr["items"] = musicItems;
        homeRows.push_back(mr);
    }
    if (!podcastItems.empty()) {                             // podcast feeds
        json pr; pr["key"] = "podcasts"; pr["title"] = "Подкасты"; pr["items"] = podcastItems;
        homeRows.push_back(pr);
    }
    if (!dlnaItems.empty()) {                                // dlna media server
        json dr; dr["key"] = "dlna"; dr["title"] = "Медиасервер (DLNA)"; dr["items"] = dlnaItems;
        homeRows.push_back(dr);
    }
    if (!availItems.empty()) homeRows.push_back(availRow);   // playable-now next

    // "Популярное у вас" (#29): playable titles ranked by popularity (log votes) blended with rating —
    // surfaces owned crowd-pleasers, distinct from the rating-only "Сейчас доступно".
    if (avail.size() >= 4) {
        auto popScore = [&](const std::string &id) {
            const json &t = titles[id];
            return std::log10(t.value("imdbVotes", 0.0) + 10.0) * 2.0 + t.value("imdb", 0.0);
        };
        std::vector<std::string> pop = avail;
        std::stable_sort(pop.begin(), pop.end(), [&](const std::string &a, const std::string &b) { return popScore(a) > popScore(b); });
        json items = json::array();
        for (size_t i = 0; i < pop.size() && i < 30; ++i) items.push_back(pop[i]);
        homeRows.push_back(json{{"key", "popular"}, {"title", "Популярное у вас"}, {"items", items}});
    }

    // "Новинки недели" (#24): titles whose canonical id was first seen within the last 7 days, tracked
    // across builds in first_seen.json (next to the catalog cache) — works for ALL sources via the merged
    // canonical id, not just local file mtime. A persisted "__epoch" marks when tracking began: only ids
    // first seen STRICTLY AFTER the epoch count as new, so a rebuild minutes after the first build does
    // NOT flag the entire pre-existing library (the epoch is set, and every existing id == the epoch time,
    // not after it). The first build (no epoch yet) stamps everything and shows no row. The map is rebuilt
    // from the live `avail` set each time, so ids that leave the catalog are pruned rather than accreting.
    {
        std::string fsPath = (gwCacheRoot() / "first_seen.json").string();
        json fsOld = json::object();
        if (!fsPath.empty()) { std::ifstream f(fsPath, std::ios::binary); if (f) { json j = json::parse(f, nullptr, false); if (j.is_object()) fsOld = j; } }
        const long long now = nowMs(), weekMs = 7LL * 24 * 3600 * 1000;
        const bool hadEpoch = fsOld.contains("__epoch") && fsOld["__epoch"].is_number_integer();
        const long long epoch = hadEpoch ? fsOld["__epoch"].get<long long>() : now;
        json fsNew = json::object();
        fsNew["__epoch"] = epoch;
        json items = json::array();
        for (const auto &id : avail) {                 // avail is best-first → row stays best-first
            // Carry forward a prior timestamp (so a title keeps its real first-seen); a never-seen id is
            // stamped `now`. Building fsNew only from `avail` prunes ids that have left the catalog.
            long long ts = (fsOld.contains(id) && fsOld[id].is_number_integer()) ? fsOld[id].get<long long>() : now;
            fsNew[id] = ts;
            if (hadEpoch && ts > epoch && now - ts <= weekMs && items.size() < 30) items.push_back(id);
        }
        // Atomic: a truncated first_seen.json parses to an empty object, which resets the epoch to
        // "now" — and the «Новинки недели» row then stays empty for a week, with nothing logged.
        if (!fsPath.empty() && !ump::writeFileAtomic(fsPath, fsNew.dump()))
            std::cerr << "warning: could not write " << fsPath
                      << " — the «Новинки недели» row may be wrong next build" << std::endl;
        if (hadEpoch && !items.empty())
            homeRows.push_back(json{{"key", "newweek"}, {"title", "Новинки недели"}, {"items", items}});
    }

    for (const auto &r : imdbRows) homeRows.push_back(r);     // IMDb charts + genre rows

    // Genre browse over the PLAYABLE catalog (distinct from the IMDb-chart genre rows, which are global
    // discovery with mostly-unowned titles): "<Genre> · доступно" rows of what the user can play now,
    // top genres by owned count. avail is already deduped + IMDb-rating-sorted, so each row is best-first.
    {
        std::map<std::string, std::vector<std::string>> byGenre;
        for (const auto &id : avail) {
            const json &t = titles[id];
            if (!t.is_object() || !t.contains("genres") || !t["genres"].is_array()) continue;
            std::set<std::string> seenG;   // count a title once per genre
            for (const auto &g : t["genres"]) {
                if (!g.is_string()) continue;
                const std::string gn = g.get<std::string>();
                if (gn.empty() || !seenG.insert(gn).second) continue;
                byGenre[gn].push_back(id);
            }
        }
        std::vector<std::pair<std::string, size_t>> ranked;
        for (auto &[g, ids] : byGenre) if (ids.size() >= 4) ranked.emplace_back(g, ids.size());
        std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
        for (size_t i = 0; i < ranked.size() && i < 5; ++i) {
            const std::string &g = ranked[i].first;
            json items = json::array();
            for (const auto &id : byGenre[g]) { if (items.size() >= 30) break; items.push_back(id); }
            homeRows.push_back(json{{"key", "availgenre_" + g}, {"title", g + " · доступно"}, {"items", items}});
        }
    }

    json cat;
    cat["titles"] = titles;
    cat["homeRows"] = homeRows;
    cat["continue"] = json::array();
    cat["episodes"] = episodes;
    cat["dubs"] = json::array();
    cat["sources"] = json::array({"umedia"});
    // Hero = the highest-rated playable title (falls back to the first chart item, then empty).
    if (!availItems.empty())
        cat["featuredId"] = availItems[0].get<std::string>();
    else if (!imdbRows.empty() && !imdbRows[0]["items"].empty())
        cat["featuredId"] = imdbRows[0]["items"][0].get<std::string>();
    else
        cat["featuredId"] = std::string();
    // Signed in: the account's YouTube Music shelves (fetched above), spliced as the refresh splices them.
    if (ytmSignedIn) {
        umpgw::YtmSplice sp = umpgw::spliceYtMusicShelf(cat, ytmAccount);
        if (sp.ok()) cat = std::move(sp.catalog);
    }
    return cat;
}

} // namespace

int main(int argc, char **argv) {
    // .env loader (#27): keep all UMP_* config in one file next to the gateway. Read UMP_ENV_FILE
    // (or ".env" then "umediaplus.env" in the CWD) BEFORE anything reads the environment, and set each
    // pair ONLY when that var isn't already in the real environment (an explicit `set` always wins).
    {
        std::string envPath;
        if (const char *p = std::getenv("UMP_ENV_FILE")) envPath = p;
        for (const char *cand : {".env", "umediaplus.env"}) {
            if (!envPath.empty()) break;
            std::error_code ec;
            if (std::filesystem::exists(cand, ec)) envPath = cand;
        }
        if (!envPath.empty()) {
            std::ifstream f(envPath, std::ios::binary);
            if (f) {
                std::ostringstream ss; ss << f.rdbuf();
                int applied = 0;
                for (const auto &[k, v] : ump::parseDotEnv(ss.str())) {
                    if (std::getenv(k.c_str())) continue;   // real env wins; never clobber
#ifdef _WIN32
                    _putenv_s(k.c_str(), v.c_str());
#else
                    setenv(k.c_str(), v.c_str(), /*overwrite=*/0);
#endif
                    ++applied;
                }
                std::cout << "Loaded " << applied << " var(s) from " << envPath << std::endl;
            }
        }
    }

    // Make the storage roots exist up front (UMP_DATA_DIR may point at a fresh dir on another disk),
    // so the very first write of any cache/state file succeeds. Reads tolerate a missing dir already.
    {
        std::error_code ec;
        std::filesystem::create_directories(gwCacheRoot(), ec);
        std::filesystem::create_directories(gwStateRoot(), ec);
        std::cout << "Storage: caches+downloads -> " << gwCacheRoot().string()
                  << " | state -> " << gwStateRoot().string() << std::endl;
    }

    // The interpreter probes (perf 03.11.2026, G7): `import av` and `-m yt_dlp --version` cost a python
    // start each — ~0.15 s and, with yt-dlp's import, ~0.45 s — and ran one after the other right before
    // listen(). They start here and run alongside the index loads; their answers (and log lines, in the
    // same order) are taken where they always were, further down ("Prepared copies", "streams resolved via").
    struct ProbeResult { std::string exe, path; std::vector<std::string> log; };
    // PROBE for an interpreter that can actually run the encoder, do not just assume "python" works.
    // The gateway is started by the task scheduler, whose PATH resolved "python" to an interpreter
    // without PyAV: the conversion then failed once per episode with "PyAV is not installed", and
    // nothing upstream could tell that apart from a broken file. Ask each candidate to import it.
    // PROBE: an interpreter that can actually `import av`, and the PYTHONPATH it needs to do so.
    // PyAV is installed in the per-user site-packages here, and a gateway started by the task scheduler
    // has no APPDATA in its environment, so Python computes no user site: `import av` fails for every
    // interpreter while the identical command works in a terminal. Ask the interpreter itself where its
    // user site would be, then re-probe with that on PYTHONPATH.
    auto pyavProbe = std::async(std::launch::async, [] {
        ProbeResult out;
        std::vector<std::string> cands;
        if (const char *p = std::getenv("UMP_PYTHON"); p && *p) cands.emplace_back(p);
        // The gateway's OWN environment first (tools/setup-prepare-python.ps1 creates it). A service
        // started by the task scheduler does not resolve the per-user site-packages where `pip install`
        // puts things by default, so relying on the machine's Python is how this silently stayed off.
        cands.emplace_back("python");
        cands.emplace_back("C:/Program Files/Python313/python.exe");
        if (const char *up = std::getenv("USERPROFILE"); up && *up)
            cands.emplace_back(std::string(up) + "/AppData/Local/Programs/Python/Python313/python.exe");
        for (const std::string &c : cands) {
            std::string why;
            auto probe = [&](const std::vector<std::string> &env) {
                why.clear();
                return ump::runProcess(c, {"-c", "import av"},
                                       [&why](const std::string &l) { why = l; },   // keep the LAST line
                                       /*lowPriority=*/false, env);
            };
            if (probe({}) == 0) { out.exe = c; return out; }
            // Where WOULD this interpreter keep per-user packages? USERPROFILE survives in the task's
            // environment even when APPDATA does not, so derive it from there.
            std::string userSite;
            ump::runProcess(c,
                            {"-c",
                             "import sys,os;print(os.path.join(os.environ.get('APPDATA') or "
                             "os.path.join(os.path.expanduser('~'),'AppData','Roaming'),'Python',"
                             "'Python%d%d'%sys.version_info[:2],'site-packages'))"},
                            [&userSite](const std::string &l) { userSite = l; }, /*lowPriority=*/false);
            if (!userSite.empty() && probe({"PYTHONPATH=" + userSite}) == 0) {
                out.path = userSite;
                out.log.push_back("prepare: interpreter \"" + c + "\" needs PYTHONPATH=" + userSite);
                out.exe = c;
                return out;
            }
            out.log.push_back("prepare: interpreter probe \"" + c + "\" failed" + (why.empty() ? "" : " | " + why));
        }
        return out;   // empty exe = no usable interpreter; conversion stays off and says so
    });
    // Interpreter for the YouTube Music resolver. It needs the yt_dlp module (NOT PyAV), so it is probed
    // separately from the prepare encoder's interpreter above — this machine's system Python ships yt_dlp
    // while the PyAV venv may not. A standalone yt-dlp does not need this probe, but the home route does.
    std::future<ProbeResult> ytdlpProbe;
    {
        const char *ym = std::getenv("UMP_YTMUSIC"), *yx = std::getenv("UMP_YTDLP");
        const char *homeScript = std::getenv("UMP_YTDLP_HOME_SCRIPT");
        if (!(ym && std::string(ym) == "0") && (!(yx && *yx) || (homeScript && *homeScript)))
            ytdlpProbe = std::async(std::launch::async, [] {
                ProbeResult out;
                std::vector<std::string> ycands;
                if (const char *p = std::getenv("UMP_YTDLP_PYTHON"); p && *p) ycands.emplace_back(p);
                if (const char *p = std::getenv("UMP_PYTHON"); p && *p) ycands.emplace_back(p);
                ycands.emplace_back("C:/Program Files/Python313/python.exe");
                ycands.emplace_back("python");
                for (const std::string &c : ycands)
                    if (ump::runProcess(c, {"-m", "yt_dlp", "--version"}, {}, /*lowPriority=*/false) == 0) { out.exe = c; break; }
                return out;
            });
    }

    ump::Catalog catalog;
    std::string catalogPath;
    {
        const std::vector<std::string> candidates = {
            argc > 1 ? std::string(argv[1]) : std::string(),
            "data/catalog.json",
            "../data/catalog.json",
        };
        for (const std::string &c : candidates) {
            if (!c.empty() && catalog.loadFromFile(c)) { catalogPath = c; break; }
        }
        if (!catalog.loaded())
            std::cerr << "warning: could not load catalog; data routes will return 503\n";
    }

    memMark("start");
    umpgw::ViewerHistory viewingHistory(gwStateRoot());
    auto &progress = viewingHistory.positions;
    auto &progressStamps = viewingHistory.stamps;
    auto &progressFinished = viewingHistory.finished;
    auto &progressImdb = viewingHistory.imdb;
    auto &watchSessions = viewingHistory.sessions;
    auto &progressMergeMu = viewingHistory.mutex;
    // Everything the store holds, most recently WATCHED first (not most recently arrived), cut to
    // `limit` (< 0 = all). The continue row, the sync and the continue-row sweeper all read this.
    auto recentProgress = [&progress, &progressStamps](int limit, const std::string &profile) {
        std::vector<ump::ProgressEntry> rows = progress.recent(-1, profile);
        umpgw::sortByRecency(rows, progressStamps);
        if (limit >= 0 && rows.size() > static_cast<size_t>(limit)) rows.resize(static_cast<size_t>(limit));
        return rows;
    };
    {   // Stamps of records that no longer exist (a profile deleted by an older build) are dead weight.
        std::set<std::string> live;
        for (const auto &r : progress.recent(-1, std::string()))
            live.insert(umpgw::progressKey(r.id, r.s, r.e, r.dub, r.profile));
        if (const int n = progressStamps.retainOnly(live); n > 0)
            std::cout << "progress: dropped " << n << " stamps of records that no longer exist" << std::endl;
        std::set<std::string> liveIds;
        for (const auto &r : progress.recent(-1, std::string())) liveIds.insert(r.id);
        progressImdb.retainOnly(liveIds);
        // Records that are watched now but have no finish yet (the history from before the ledger): dated by
        // their stamp, else 1 — "finished, when unknown".
        int seeded = 0;
        for (const auto &r : progress.recent(-1, std::string()))
            if (umpgw::ProgressFinished::watchedAt(r.positionMs, r.durationMs)
                && progressFinished.get(r.profile, r.id, r.s, r.e) == 0) {
                const long long st = progressStamps.get(umpgw::progressKey(r.id, r.s, r.e, r.dub, r.profile));
                seeded += progressFinished.note(r.profile, r.id, r.s, r.e, st > 0 ? st : 1) ? 1 : 0;
            }
        if (seeded > 0) std::cout << "progress: " << seeded << " finished records noted from the history" << std::endl;
    }

    // IMDb ratings + chart data (tools/build_imdb.py). Optional: if the artifacts are absent the
    // gateway still serves the catalogue, just without ratings/discovery rows.
    // Loaded in the background (perf 03.11.2026, G7): nothing reads it before the catalog section below,
    // which takes the result (imdbLoad.get()) and prints these lines then.
    ump::ImdbData imdbData;
    auto imdbLoad = std::async(std::launch::async, [&imdbData] {
        std::vector<std::string> log;
        for (const std::string &c : {"data/imdb_index.json", "../data/imdb_index.json"})
            if (imdbData.loadIndex(c)) { log.push_back("IMDb index loaded from " + c); break; }
        for (const std::string &c : {"data/imdb_charts.json", "../data/imdb_charts.json"})
            if (imdbData.loadCharts(c)) { log.push_back("IMDb charts loaded from " + c); break; }
        return log;
    });
    // Source adapters: the real Umedia provider (priority 10) first, the demo clip (priority 100)
    // as a last-resort fallback. The http client outlives the server loop, so the adapter holding
    // a reference to it is safe.
    // Live umedia-catalog mode is decided up front — it also gates the demo fallback below.
    const char *ucEnv = std::getenv("UMP_UMEDIA_CATALOG");
    const bool umediaCatalogMode = ucEnv && std::string(ucEnv) == "1";

    static ump::HttplibHttpClient httpClient;
    // umedia's own transport: kept-alive connections and a 10-minute cache of its listings (P5 of the
    // perf audit, server/UmediaHttpCache.h) — the title page, /api/streams and prepareNext ask for the
    // same series and season within seconds of each other.
    static ump::HttplibHttpClient umediaHttp(/*honorProxy=*/true, /*connectSec=*/8, /*readSec=*/30, /*keepAlive=*/true);
    static umpgw::UmediaHttpCache umediaCache(umediaHttp);
    auto umedia = std::make_shared<ump::UmediaAdapter>(umediaCache);
    // TorrServer + a Torznab indexer (Jackett/Prowlarr) the user runs. NOT a playback source since
    // 2026-10-23 (it is not in the source registry below): /api/altsources lists the releases of a wished
    // title, and the HDD downloader (server/Wanted.h) fetches the one the owner picks through TorrServer
    // into the local media folder. If either is not running, the list says so and nothing else breaks.
    const char *tsEnv = std::getenv("UMP_TORRSERVER_URL");
    auto torr = std::make_shared<ump::TorrServerAdapter>(
        httpClient, tsEnv ? std::string(tsEnv) : std::string("http://127.0.0.1:8090"));
    if (const char *tz = std::getenv("UMP_TORZNAB_URL")) {
        const char *tzk = std::getenv("UMP_TORZNAB_KEY");
        torr->setTorznab(tz, tzk ? std::string(tzk) : std::string());
        std::cout << "Torznab search enabled: " << tz << std::endl;
    }
    // Jellyfin / Emby: the user's own self-hosted server. Configured via env; if unset the adapter is
    // disabled and contributes nothing (safe to always register).
    const char *jfUrl = std::getenv("UMP_JELLYFIN_URL");
    const char *jfKey = std::getenv("UMP_JELLYFIN_KEY");
    auto jelly = std::make_shared<ump::JellyfinAdapter>(
        httpClient, jfUrl ? std::string(jfUrl) : std::string(), jfKey ? std::string(jfKey) : std::string());
    if (jelly->enabled())
        std::cout << "Jellyfin source enabled: " << jfUrl << std::endl;
    // Emby: same REST API as Jellyfin, so the same adapter with id "emby" and the "emby_" id-prefix.
    // Separate env (UMP_EMBY_URL/UMP_EMBY_KEY) so a user can run both servers side by side.
    const char *ebUrl = std::getenv("UMP_EMBY_URL");
    const char *ebKey = std::getenv("UMP_EMBY_KEY");
    auto emby = std::make_shared<ump::JellyfinAdapter>(
        httpClient, ebUrl ? std::string(ebUrl) : std::string(), ebKey ? std::string(ebKey) : std::string(),
        "emby", "emby_");
    if (emby->enabled())
        std::cout << "Emby source enabled: " << ebUrl << std::endl;
    // Plex Media Server: the user's own server. Env-gated like Jellyfin.
    const char *pxUrl = std::getenv("UMP_PLEX_URL");
    const char *pxTok = std::getenv("UMP_PLEX_TOKEN");
    auto plex = std::make_shared<ump::PlexAdapter>(
        httpClient, pxUrl ? std::string(pxUrl) : std::string(), pxTok ? std::string(pxTok) : std::string());
    if (plex->enabled())
        std::cout << "Plex source enabled: " << pxUrl << std::endl;
    auto envStr = [](const char *k) { const char *v = std::getenv(k); return v ? std::string(v) : std::string(); };
    // Subsonic / Navidrome networked music server (UMP_SUBSONIC_URL/USER/PASS). Env-gated like the rest.
    auto subsonic = std::make_shared<ump::SubsonicAdapter>(
        httpClient, envStr("UMP_SUBSONIC_URL"), envStr("UMP_SUBSONIC_USER"), envStr("UMP_SUBSONIC_PASS"));
    if (subsonic->enabled()) std::cout << "Subsonic music source enabled" << std::endl;
    // Xtream Codes IPTV panel (the user's own subscription): VOD movies + series into the catalog.
    auto xtream = std::make_shared<ump::XtreamAdapter>(
        httpClient, envStr("UMP_XTREAM_URL"), envStr("UMP_XTREAM_USER"), envStr("UMP_XTREAM_PASS"));
    if (xtream->enabled()) std::cout << "Xtream IPTV source enabled" << std::endl;
    // WebDAV file share (#21, UMP_WEBDAV_URL/USER/PASS) — the user's NAS/Nextcloud video files as movies.
    auto webdav = std::make_shared<ump::WebDavAdapter>(
        httpClient, envStr("UMP_WEBDAV_URL"), envStr("UMP_WEBDAV_USER"), envStr("UMP_WEBDAV_PASS"));
    if (webdav->enabled()) std::cout << "WebDAV source enabled" << std::endl;
    // Audiobookshelf (#47, UMP_ABS_URL/UMP_ABS_TOKEN) — the user's self-hosted audiobook server.
    auto abs = std::make_shared<ump::AudiobookshelfAdapter>(httpClient, envStr("UMP_ABS_URL"), envStr("UMP_ABS_TOKEN"));
    if (abs->enabled()) std::cout << "Audiobookshelf source enabled" << std::endl;
    // YouTube Music via YouTube's internal InnerTube API (docs/24, ported from Metrolist). Metadata is
    // parsed natively by core/YouTubeMusicAdapter; the playable audio URL is resolved per-play by yt-dlp
    // (UMP_YTDLP = a yt-dlp[.exe], else `<python> -m yt_dlp`). On by default; UMP_YTMUSIC=0 turns it off.
    // ytdlpCfg->pythonExe is filled once the interpreter is probed further below (read only at play time).
    const bool ytmOn = envStr("UMP_YTMUSIC") != "0";
    const std::string ytHomeScript = envStr("UMP_YTDLP_HOME_SCRIPT");
    const bool ytHomeOn = ytmOn && !ytHomeScript.empty();
    auto ytdlpCfg = std::make_shared<umpgw::YtDlpConfig>();
    ytdlpCfg->ytdlpExe = envStr("UMP_YTDLP");
    ytdlpCfg->cookiesFile = envStr("UMP_YTDLP_COOKIES");
    ytdlpCfg->jsRuntimes = envStr("UMP_YTDLP_JS_RUNTIMES");
    ytdlpCfg->extractorArgs = envStr("UMP_YTDLP_EXTRACTOR_ARGS");
    if (ytmOn && !ytdlpCfg->cookiesFile.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(ytdlpCfg->cookiesFile, ec)) {
            std::cout << "YouTube Music: UMP_YTDLP_COOKIES points at no file (" << ytdlpCfg->cookiesFile
                      << ") - resolving without cookies" << std::endl;
            ytdlpCfg->cookiesFile.clear();
        } else {
            std::cout << "YouTube Music: yt-dlp uses cookies from " << ytdlpCfg->cookiesFile << std::endl;
            // yt-dlp 2026.08 switches to its signed-in clients (web_embedded, tv_downgraded, web) once
            // cookies are given, and those need a JS runtime for the signature challenge (docs/24).
            if (ytdlpCfg->jsRuntimes.empty())
                std::cout << "YouTube Music: cookies without UMP_YTDLP_JS_RUNTIMES - yt-dlp's signed-in clients "
                             "need a JS runtime (e.g. UMP_YTDLP_JS_RUNTIMES=node), streams may come back empty"
                          << std::endl;
        }
    }
    if (ytmOn && !ytdlpCfg->jsRuntimes.empty())
        std::cout << "YouTube Music: yt-dlp --js-runtimes " << ytdlpCfg->jsRuntimes << std::endl;
    if (ytmOn && !ytdlpCfg->extractorArgs.empty())
        std::cout << "YouTube Music: yt-dlp --extractor-args " << ytdlpCfg->extractorArgs << std::endl;
    // The guard around yt-dlp (server/YtDlp.h): links reused until shortly before they expire, one run
    // per track at a time, a cooldown once YouTube answers with its bot check / 429, and an hourly cap.
    umpgw::YtDlpResolverOptions ytdlpOpt;
    auto ytEnvInt = [](const char *k, int d) {   // clamped to a week of minutes: no overflow in the ms maths
        if (const char *v = std::getenv(k)) { try { return std::clamp(std::stoi(v), 0, 10080); } catch (...) {} }
        return d;
    };
    if (const int m = ytEnvInt("UMP_YTDLP_COOLDOWN_MIN", 20); m > 0) ytdlpOpt.cooldownMs = m * 60 * 1000LL;
    if (const int m = ytEnvInt("UMP_YTDLP_COOLDOWN_MAX_MIN", 120); m > 0) ytdlpOpt.maxCooldownMs = m * 60 * 1000LL;
    ytdlpOpt.maxRunsPerHour = ytEnvInt("UMP_YTDLP_MAX_PER_HOUR", 40);
    // The resolved links survive a restart (YtDlp.h): a track played before it replays without a run.
    // UMP_YTDLP_KEEP_LINKS=0: memory only, as before.
    if (envStr("UMP_YTDLP_KEEP_LINKS") != "0") ytdlpOpt.persistPath = (gwCacheRoot() / "ytdlp_links.json").string();
    // Signed in, a song's audio first asks yt-dlp's tv_downgraded client alone (server/YtDlpFast.h: ~1 s
    // less a track), falling back to the ordinary run when that gives no audio-only link.
    // Both routes use the same account file, which yt-dlp can update at the end of a resolve.
    const auto ytCookieMutex = ytHomeOn && !ytdlpCfg->cookiesFile.empty() ? std::make_shared<std::mutex>() : nullptr;
    const auto runYt = [ytCookieMutex](const umpgw::YtDlpConfig &cfg, const std::string &key) {
        std::unique_lock<std::mutex> lock;
        if (ytCookieMutex) lock = std::unique_lock<std::mutex>(*ytCookieMutex);
        return umpgw::runYtDlp(cfg, key);
    };
    auto ytFast = std::make_shared<umpgw::YtDlpFastRunner>(runYt);
    if (ytmOn && umpgw::YtDlpFastRunner::applies(*ytdlpCfg))
        std::cout << "YouTube Music: yt-dlp asks " << umpgw::kYtDlpFastArgs
                  << " first (the ordinary client set when that gives no audio)" << std::endl;
    auto ytResolver = std::make_shared<umpgw::YtDlpResolver>(
        [ytdlpCfg, ytFast](const std::string &videoId) { return (*ytFast)(*ytdlpCfg, videoId); }, ytdlpOpt);
    auto ytdlpHomeCfg = std::make_shared<umpgw::YtDlpConfig>(*ytdlpCfg);
    auto ytHomeResolver = ytResolver;
    if (ytHomeOn) {
        ytdlpHomeCfg->pythonScript = ytHomeScript;
        ytdlpHomeCfg->ytdlpExe.clear();
        auto homeOpt = ytdlpOpt;
        if (!homeOpt.persistPath.empty()) homeOpt.persistPath = (gwCacheRoot() / "ytdlp_home_links.json").string();
        auto homeFast = std::make_shared<umpgw::YtDlpFastRunner>(runYt);
        ytHomeResolver = std::make_shared<umpgw::YtDlpResolver>(
            [ytdlpHomeCfg, homeFast](const std::string &videoId) { return (*homeFast)(*ytdlpHomeCfg, videoId); }, homeOpt);
        std::cout << "YouTube: home route for LAN players via " << ytHomeScript << std::endl;
    }
    const auto clientYtResolver = [&](const httplib::Request &req) {
        return umpgw::isThisMachine(req.remote_addr, req.local_addr) ? ytResolver : ytHomeResolver;
    };
    // InnerTube is https-only and the shared httplib client has no OpenSSL here, so give this one
    // adapter a curl-backed TLS client (lives for the program's duration, like httpClient).
    static umpgw::CurlHttpClient ytmusicHttp;
    // UMP_YTMUSIC_PROXY: the InnerTube METADATA (search, browse, the home feed, album track lists) leaves
    // through this proxy (start-gateway.ps1: the local Xray tunnel), so the hot path does not wear out the
    // home IP with YouTube; while the proxy gives no answer the requests go direct (CurlHttpClient).
    if (const std::string ytmProxy = envStr("UMP_YTMUSIC_PROXY"); ytmOn && !ytmProxy.empty()) {
        ytmusicHttp.setProxyWithFallback(ytmProxy);
        std::cout << "YouTube Music: metadata via " << ytmProxy
                  << " (direct while it gives no answer)" << std::endl;
    }
    auto ytmusic = std::make_shared<ump::YouTubeMusicAdapter>(
        ytmusicHttp,
        [ytResolver](const std::string &videoId) { return ytResolver->resolve(videoId); },
        ytmOn);
    ytmusic->setParallelSearch(true);   // songs/albums/playlists at once: CurlHttpClient is one process a request
    // UMP_YTMUSIC_COOKIES: the account's youtube.com cookies (a Netscape cookies.txt) — every InnerTube request
    // is then the account's own (server/YtCookieAuth.h): the liked songs, its playlists and radio, the personal
    // home feed (fetchYtMusicPersonal). The file is read in place and again whenever it changes; its values
    // never reach a log line, an API answer or a command line. Unset = anonymous, exactly as before.
    std::shared_ptr<umpgw::YtCookieAuth> ytmAuth;
    if (const std::string ck = envStr("UMP_YTMUSIC_COOKIES"); ytmOn && !ck.empty()) {
        ytmAuth = std::make_shared<umpgw::YtCookieAuth>(ck);
        ytmusic->setAuth([ytmAuth] { return ytmAuth->headers(); });
        const auto st = ytmAuth->status();
        if (st.signedIn)
            std::cout << "YouTube Music: signed in with the cookies from " << ck << " (" << st.cookies
                      << " cookies; the account's library, radio and home feed)" << std::endl;
        else
            std::cout << "YouTube Music: UMP_YTMUSIC_COOKIES (" << ck << ") gives no signed-in session - "
                      << st.error << "; anonymous until it does" << std::endl;
    }
    // YouTube itself (docs/25-youtube.md): any video — search, the account's home and subscriptions, channels,
    // playlists, related. The same curl client (metadata through UMP_YTMUSIC_PROXY) and the same account as
    // YouTube Music; a video plays as a "ytv_" card through ytmusic's resolver (yt-dlp), never from browsing.
    // UMP_YOUTUBE=0 turns the tab off.
    auto youtube = std::make_shared<ump::YouTubeAdapter>(ytmusicHttp, ytmOn && envStr("UMP_YOUTUBE") != "0");
    if (ytmAuth) youtube->setAuth([ytmAuth] { return ytmAuth->headersFor("www.youtube.com", "https://www.youtube.com"); });
    umpgw::YouTubeAnswers youtubeKept;
    // What the TV watches goes into the account's own YouTube history, with its resume point (server/YouTubeHistory.h,
    // fed by /api/remote/state). UMP_YOUTUBE_HISTORY=0 turns it off.
    umpgw::YouTubeWatchHistory ytHistory(*youtube, youtube->enabled() && envStr("UMP_YOUTUBE_HISTORY") != "0", (gwStateRoot() / "youtube_history_outbox.json").string());
    if (youtube->enabled())
        std::cout << "YouTube enabled (InnerTube WEB; " << (youtube->signedIn() ? "signed in: home and subscriptions" : "anonymous: search, channels, playlists")
                  << "; videos play as ytv_ cards through yt-dlp)" << std::endl;
    if (ytmusic->enabled())
        std::cout << "YouTube Music source enabled (InnerTube; streams via yt-dlp: links reused until they expire, "
                  << ytdlpOpt.cooldownMs / 60000 << "-" << ytdlpOpt.maxCooldownMs / 60000
                  << " min pause after a bot check, "
                  << (ytdlpOpt.maxRunsPerHour > 0 ? std::to_string(ytdlpOpt.maxRunsPerHour) + " runs/h max)" : "no hourly cap)")
                  << std::endl;
    // SSRF allowlist for the /api/img proxy: the hosts of the user's CONFIGURED sources are trusted even
    // when they're private IPs (their posters are legit LAN fetches); any OTHER private/loopback host is
    // refused so the proxy can't be pivoted to arbitrary internal services. Public hosts always pass.
    std::set<std::string> imgAllowHosts;
    for (const char *k : {"UMP_JELLYFIN_URL", "UMP_EMBY_URL", "UMP_PLEX_URL", "UMP_XTREAM_URL",
                          "UMP_SUBSONIC_URL", "UMP_WEBDAV_URL", "UMP_ABS_URL", "UMP_DLNA_URL", "UMP_TORRSERVER_URL"})
        if (const char *v = std::getenv(k)) { std::string h = hostPortOf(v); if (!h.empty()) imgAllowHosts.insert(h); }
    // TMDB art enrichment (UMP_TMDB_KEY), OpenSubtitles (UMP_OPENSUBTITLES_KEY), Trakt sync
    // (UMP_TRAKT_CLIENT_ID + UMP_TRAKT_TOKEN). Each disabled (no calls) unless configured.
    umpgw::CurlHttpClient metadataHttp;
    auto tmdb = std::make_shared<ump::Tmdb>(metadataHttp, envStr("UMP_TMDB_KEY"), envStr("UMP_TMDB_BASE"));
    if (tmdb->enabled()) std::cout << "TMDB enrichment enabled" << std::endl;

    // ---- TMDB relay (UMP_TMDB_RELAY = http://<vps>:8449/<token>) --------------------------------
    // The gateway's route to TMDB for episode names/stills and for TMDB images. Plain HTTP on purpose:
    // this client has no TLS (see HttplibHttpClient.h), which is exactly why the https-only TMDB API
    // was dead here — the warning that used to sit in .env ("never give the gateway a TMDB key, it
    // stalls every build") described https calls that could never complete, not TMDB as such. The
    // relay adds the API key itself, so none lives on this PC. Its OWN http client: no UMP_HTTP_PROXY
    // (the launcher's proxy exits on the same VPS — see HttplibHttpClient's constructor) and short
    // timeouts, so a dead VPS costs a few seconds per attempt, not the 30 s umedia reads are allowed.
    // The token is a credential: it never leaves this process — not in /api/config, not in any URL the
    // clients get (image URLs stay canonical; imgFetchCached picks the relay per fetch).
    std::string tmdbRelay = envStr("UMP_TMDB_RELAY");
    while (!tmdbRelay.empty() && (tmdbRelay.back() == '/' || tmdbRelay.back() == ' ')) tmdbRelay.pop_back();
    if (!tmdbRelay.empty() && tmdbRelay.rfind("http://", 0) != 0) {
        std::cerr << "warning: UMP_TMDB_RELAY must be a plain http:// URL (this gateway has no TLS) — relay off" << std::endl;
        tmdbRelay.clear();
    }
    static ump::HttplibHttpClient relayHttp(/*honorProxy=*/false, /*connectSec=*/4, /*readSec=*/15);
    ump::Tmdb relayTmdb(relayHttp, std::string(), tmdbRelay.empty() ? std::string() : tmdbRelay + "/tmdb/3",
                        /*keylessBase=*/!tmdbRelay.empty());
    if (!tmdbRelay.empty()) std::cout << "TMDB relay: on (episode names/stills + TMDB images)" << std::endl;

    // Episode names + stills (server/EpisodeMeta.h): the offline seed + the runtime cache, filled
    // through the relay. Without a relay it is read-only (seed + whatever an earlier run cached).
    umpgw::EpisodeMetaStore::Options epMetaOpts;
    epMetaOpts.cachePath = (gwCacheRoot() / "episode_meta.json").string();
    if (const char *em = std::getenv("UMP_EPISODE_MAP"); em && *em) epMetaOpts.seedPaths.push_back(em);   // test/override hook
    for (const char *c : {"data/episode_map.json", "../data/episode_map.json", "../../data/episode_map.json"})
        epMetaOpts.seedPaths.push_back(c);
    umpgw::EpisodeMetaStore epMeta(epMetaOpts, tmdbRelay.empty() ? (tmdb->enabled() ? tmdb.get() : nullptr) : &relayTmdb);
    // Age ratings (server/AgeRatings.h): TMDB's certificates through the same relay, one paced pass per
    // published catalog (the source and the start are wired up below, next to the episode-meta filler).
    // Every catalog title's `age` was empty — and empty passes the parental cap — until this.
    umpgw::AgeRatingStore::Options ageOpts;
    ageOpts.cachePath = (gwCacheRoot() / "age_ratings.json").string();
    if (const char *v = std::getenv("UMP_AGE_RATINGS_PACE_MS")) { try { ageOpts.paceMs = std::max(0, std::stoi(v)); } catch (...) {} }   // tests: 0
    umpgw::AgeRatingStore ageRatings(ageOpts, tmdbRelay.empty() ? (tmdb->enabled() ? tmdb.get() : nullptr) : &relayTmdb);
    // Recommendation features (server/RecMetaStore.h): TMDB collaborative graph, keywords, credits and
    // franchise collections cached to rec_meta.json. Silent no-op when TMDB is not configured;
    // hybrid engine degrades cleanly to local signals.
    umpgw::RecMetaStore::Options recMetaOpts;
    recMetaOpts.cachePath = (gwCacheRoot() / "rec_meta.json").string();
    if (const char *v = std::getenv("UMP_REC_META_PACE_MS")) { try { recMetaOpts.paceMs = std::max(0, std::stoi(v)); } catch (...) {} }
    umpgw::RecMetaStore recMeta(recMetaOpts, tmdbRelay.empty() ? (tmdb->enabled() ? tmdb.get() : nullptr) : &relayTmdb);
    memMark("episode meta + age ratings + rec meta");
    // How long /api/umedia/series may wait for the season the user just opened. The umedia browse it
    // does anyway takes 0.5–2.5 s and runs in parallel, so this rarely adds anything visible.
    const int epMetaBudgetMs = [] {
        if (const char *v = std::getenv("UMP_EPISODE_META_BUDGET_MS")) { try { return std::max(0, std::stoi(v)); } catch (...) {} }
        return 3000;
    }();
    // ref / title -> tconst over the IMDb series index + the umedia crawl index (both loaded below).
    umpgw::TconstResolver tconstResolver;
    ump::OpenSubtitles opensubs(httpClient, envStr("UMP_OPENSUBTITLES_KEY"), envStr("UMP_OPENSUBTITLES_BASE"));
    if (opensubs.enabled()) std::cout << "OpenSubtitles enabled" << std::endl;
    ump::TraktClient trakt(httpClient, envStr("UMP_TRAKT_CLIENT_ID"), envStr("UMP_TRAKT_TOKEN"), envStr("UMP_TRAKT_BASE"));
    if (trakt.enabled()) std::cout << "Trakt sync enabled" << std::endl;

    // Server-side watchlist: per-profile (#36) cross-device lists of catalog ids, persisted to disk. Shape
    // is {profileId: [ids]} with "" = the default/global list; a legacy bare-array file migrates into "".
    umpgw::ViewerLibrary viewerLibrary((gwStateRoot() / "server_watchlist.json").string());

    // Server profile registry (#12): the cross-device list of viewer profiles [{id,name,avatarColor,
    // isKids,maxAge,pinHash}], persisted so any client shares it. pinHash is never echoed (GET reports
    // hasPin instead). Deleting a profile cascades to erasing that profile's watch progress.
    umpgw::ViewerProfiles viewerProfiles(gwStateRoot());
    auto &profilesMutex = viewerProfiles.mutex;
    auto &profiles = viewerProfiles.entries;
    const auto publicProfile = umpgw::ViewerProfiles::publicProfile;
    // Effective content-age cap for a request's ?profile= (#22): a kids profile / one with maxAge bounds
    // the catalog even when the client sends no explicit ?maxAge. INT_MAX = no cap from the profile.
    auto profileCapFor = [&](const httplib::Request &req) -> int {
        if (!req.has_param("profile")) return std::numeric_limits<int>::max();
        const std::string pid = req.get_param_value("profile");
        std::lock_guard<std::mutex> lk(profilesMutex);
        // Match on the id OR the display name. The clients send Settings.profileName («Гость»),
        // never the slugified id the server generates — so an id-only comparison never matched and
        // this quietly returned "no cap" for every request that bothered to pass ?profile=.
        for (const auto &p : profiles)
            if (p.is_object() && (p.value("id", std::string()) == pid
                                  || p.value("name", std::string()) == pid)) {
                if (p.contains("maxAge") && p["maxAge"].is_number_integer() && p["maxAge"].get<int>() > 0) return p["maxAge"].get<int>();
                if (p.value("isKids", false)) return 12;   // kids profile w/o explicit maxAge → 12+
                break;
            }
        return std::numeric_limits<int>::max();
    };
    // Is `id` a registered profile? Used to reject writes to arbitrary profile ids so an unbounded set of
    // ?profile= values can't accrete persisted watchlist keys (the empty default "" is always valid).
    auto profileExists = [&](const std::string &id) -> bool {
        if (id.empty()) return true;
        std::lock_guard<std::mutex> lk(profilesMutex);
        for (const auto &p : profiles)
            if (p.is_object() && p.value("id", std::string()) == id) return true;
        return false;
    };

    // Web-remote command relay (#29): a phone hits POST /api/remote, the running client polls
    // GET /api/remote/poll and executes. In-memory, monotonically-sequenced.
    std::mutex remoteMutex;
    umpgw::RemoteDevices remoteDevices;
    // Long-poll (perf audit 03.11.2026, P7): a poll with &wait=S sleeps here until a command arrives, so
    // the TV and the PC's helpers hear it at once instead of at their next 0.3–0.7 s tick, and ~30× fewer
    // requests reach the gateway. Woken by POST /api/remote, and — for &stateWake=1 — by the TV's
    // now-playing `kind` changing (troy_3d follows what is on the screen).
    std::condition_variable remoteCv;
    long long remoteStateGen = 0;   // bumped when the pushed state's `kind` changes
    std::string remoteStateKind;
    std::vector<json> remoteCmds;   // each: {seq, action, arg}
    // Seeded from the wall clock, not 0: the TV client keeps its `since` cursor across a gateway
    // restart, so a sequence starting over at 1 was below that cursor and every new command was
    // silently skipped until the counter caught up (2026-10-17: after the 16:19 restart the TV
    // executed none of HA's commands, «включи шрек» included). Milliseconds since the epoch stay above any
    // cursor an earlier run handed out and fit a double exactly, which is how the client parses seq.
    long long remoteSeq = nowMs();
    json remoteState = json::object();   // #10: the client's last-pushed now-playing {title,id,s,e,pos,dur,playing}
    long long remoteStateMs = 0;         // when it was pushed; the poll treats stale state as empty (crash-safe)

    const std::string localMediaDir = envStr("UMP_LOCAL_MEDIA_DIR");
    umpgw::MediaDirectory mediaDirectory(localMediaDir);
    mediaDirectory.status();   // the network folder is probed outside the startup thread

    // The HDD kept spinning while a TV is in use (server/HddKeepWarm.h): a saver piece opened after 45 min of
    // an episode from /cache waited 5.4 s for the disk to spin up (TV, 03.11.2026 21:02). One 16 KB read when
    // nothing read the disk for UMP_HDD_KEEPWARM_S (240; 0 = off) and a TV asked something within 10 min.
    umpgw::HddKeepWarmOptions hddWarmOpt;
    {
        long long s = 240;
        if (const char *v = std::getenv("UMP_HDD_KEEPWARM_S")) { try { s = std::clamp(std::stoll(v), 0LL, 86400LL); } catch (...) {} }
        hddWarmOpt.intervalMs = s * 1000;
    }
    umpgw::HddKeepWarm hddKeepWarm(hddWarmOpt,
                                   localMediaDir.empty() ? umpgw::HddKeepWarm::Touch() : umpgw::HddKeepWarm::Touch(umpgw::HddTouchReader(localMediaDir)),
                                   nullptr, [](const std::string &m) { std::cout << m << std::endl; });
    // Local files are surfaced by the live-catalog projection; without it the «На HDD» row is never
    // built, so a configured folder would silently do nothing. Make that explicit.
    if (!localMediaDir.empty() && !umediaCatalogMode)
        std::cerr << "warning: UMP_LOCAL_MEDIA_DIR is set but UMP_UMEDIA_CATALOG=1 is not — "
                     "local files are only shown in the live catalog (set UMP_UMEDIA_CATALOG=1)\n";
    ump::SourceRegistry sources;
    sources.add(umedia);
    sources.add(jelly);   // disabled internally when no URL/key — videoEnabledByPriority() skips it
    sources.add(emby);    // same adapter, "emby_" prefix; disabled unless UMP_EMBY_URL/KEY set
    sources.add(plex);    // same: disabled unless UMP_PLEX_URL/TOKEN set
    sources.add(xtream);  // IPTV VOD; disabled unless UMP_XTREAM_URL/USER/PASS set
    sources.add(subsonic);// audio source; disabled unless UMP_SUBSONIC_* set
    sources.add(webdav);  // WebDAV file share (#21); disabled unless UMP_WEBDAV_* set
    sources.add(abs);     // Audiobookshelf (#47); disabled unless UMP_ABS_URL/TOKEN set
    sources.add(ytmusic); // YouTube Music (InnerTube); disabled when UMP_YTMUSIC=0
    // The demo clip is a last-resort fallback for DEMO mode only (the bundled catalog has no real
    // streams). In live umedia-catalog mode an unresolvable title must surface a real error to the
    // player, not silently play an unrelated demo clip.
    if (!umediaCatalogMode)
        sources.add(std::make_shared<ump::DemoAdapter>());

    // Optional umedia-catalog mode: /api/catalog serves the live Umedia projection. The build does live
    // network walks (umedia browse + IMDb resolve) and takes ~60-90s, so we INSTANT-START from a disk
    // cache when one exists and rebuild live in the background, then atomically swap in the fresh result.
    // Readers hold a shared_ptr to an immutable snapshot, so a background swap never races a request and
    // no lock is held across the slow adapter calls. First run (no cache yet) builds synchronously.
    // NOTE: a cached launch shows the PREVIOUS catalog until the background rebuild finishes; freshly
    // added local files therefore appear after the rebuild (or on the next launch).
    struct CatalogSnapshot {
        std::string json;
        nlohmann::json parsed;                          // the catalog parsed ONCE (read endpoints deref, no re-parse)
        // The core Catalog over this snapshot for /api/search, /api/title, /api/episodes… — built once, on the
        // first such request (perf 03.11.2026, G8): ~3 MB per snapshot that only troy's search and the legacy
        // routes read, and every published snapshot used to build it up front.
        std::unordered_set<std::string> nativeEpisodeKeys;
        bool usesSourceEpisodes(const std::string &key) const {
            if (nativeEpisodeKeys.contains(key)) return true;
            const auto cat = umpgw::umediaCatKey(key);
            return !cat.empty() && nativeEpisodeKeys.contains("cat:" + cat);
        }
        mutable std::once_flag searchOnce;
        mutable std::shared_ptr<ump::Catalog> searchCatBuilt;
        ump::Catalog *searchCat() const {
            std::call_once(searchOnce, [this] {
                auto c = std::make_shared<ump::Catalog>();
                // From the tree this snapshot already holds (the same document as its text): no second DOM.
                if (parsed.is_object() && !parsed.empty()) c->loadFromTree(ump::CatalogTree{parsed});
                else c->loadFromString(json);   // the member string (it shadows the alias in-class)
                searchCatBuilt = std::move(c);
            });
            return searchCatBuilt.get();
        }
        long long builtAtMs = 0;                        // wall-clock build time (epoch ms), 0 if unknown (old cache)
        std::map<std::string, int> sourceCounts;        // source id -> #titles it contributed (build-time reachability)
        std::map<std::string, std::string> idToRef;   // catalog id (or "<id>|s|e" for local episodes) -> ref
        std::map<std::string, std::vector<std::string>> offers;  // canonical imdb_<tconst> -> [source ids], best-first
        nlohmann::json collections;                     // #33: franchise groups, computed ONCE per snapshot
                                                        // (member 'json' above shadows the alias in-class)
        nlohmann::json projection;                      // what it was built from (see projectionNow), null = older cache
        long long ytmusicAtMs = 0;                      // when its YouTube Music shelf was fetched (a build, or the
                                                        // shelf refresh — which leaves builtAtMs alone), 0 = unknown
    };
    std::mutex snapMutex;
    std::shared_ptr<const CatalogSnapshot> snap = std::make_shared<CatalogSnapshot>();
    auto getSnap = [&]() -> std::shared_ptr<const CatalogSnapshot> {
        std::lock_guard<std::mutex> lk(snapMutex); return snap;
    };
    // Playback follows the list the TV was handed (YouTubeMusicAdapter::setTrackPin): row n of a YouTube Music
    // card in the published catalog names the song it plays — a mix, a radio or the liked songs may have moved
    // on since, and a list the gateway assembled cannot be fetched again at all.
    ytmusic->setTrackPin([&](const std::string &ref, int n) -> std::string {
        const auto sp = getSnap();
        const json &cat = sp->parsed;
        if (!cat.is_object()) return {};
        const auto eps = cat.find("episodes");
        if (eps == cat.end() || !eps->is_object()) return {};
        const auto card = eps->find(ref);
        if (card == eps->end() || !card->is_object()) return {};
        const auto s1 = card->find("1");
        if (s1 == card->end() || !s1->is_array()) return {};
        for (const auto &row : *s1)
            if (row.is_object() && row.value("n", 0) == n) return row.value("vid", std::string());
        return {};
    });
    // Every newly published catalog wakes the episode-meta filler (see below): the catalog's series
    // are the ones most likely to be opened next, and their embedded episode rows only get the new
    // names/stills if someone re-overlays the snapshot once the store has them.
    std::mutex epFillMu;
    std::condition_variable epFillCv;
    bool epFillWanted = false, epFillStop = false;
    // …and the YouTube Music shelf refresh (see below), which works out from the published snapshot
    // when the shelf is due next — a build that came back without the shelf makes that "soon".
    std::mutex ytmRefreshMu;
    std::condition_variable ytmRefreshCv;
    bool ytmRefreshWoken = false, ytmRefreshStop = false;
    // …and the umedia film matcher (below), which looks at the films a published catalog still calls
    // «нет источника». filmMatchAsks: films a viewer asked about («Желаемое») — looked at first, no pause.
    struct FilmAsk { std::string tconst, title, orig; int year = 0; };
    std::mutex filmMatchMu;
    std::condition_variable filmMatchCv;
    bool filmMatchWoken = true, filmMatchStop = false, filmMatchSplice = false;   // guarded by filmMatchMu
    std::deque<FilmAsk> filmMatchAsks;                                             // guarded by filmMatchMu
    auto publishSnap = [&](std::shared_ptr<const CatalogSnapshot> s) {
        { std::lock_guard<std::mutex> lk(snapMutex); snap = std::move(s); }
        { std::lock_guard<std::mutex> lk(epFillMu); epFillWanted = true; }
        epFillCv.notify_all();
        ageRatings.wake();
        { std::lock_guard<std::mutex> lk(ytmRefreshMu); ytmRefreshWoken = true; }
        ytmRefreshCv.notify_all();
        { std::lock_guard<std::mutex> lk(filmMatchMu); filmMatchWoken = true; }
        filmMatchCv.notify_all();
    };
    // Observability (I3/I9): the outcome of the last catalog build, surfaced via /api/health. Guarded by
    // its own mutex; written by the (joined) rebuild threads and the manual-rebuild handler.
    std::mutex obsMutex;
    std::string rebuildOutcome = umediaCatalogMode ? std::string("pending") : std::string("n/a");
    long long rebuildAtMs = 0;
    auto setRebuild = [&](const std::string &o) { std::lock_guard<std::mutex> lk(obsMutex); rebuildOutcome = o; rebuildAtMs = nowMs(); };
    // …and of the YouTube Music shelf refresh: its last outcome, when, and when it is due next.
    std::string ytmRefreshOutcome = "n/a";
    long long ytmRefreshAtMs = 0, ytmRefreshNextMs = 0;
    // Manual-rebuild infra (I9): an atomic guard so only one runs at a time + a tracked thread joined on exit.
    std::atomic<bool> rebuilding{false};
    std::thread manualRebuildThread;

    // Fill the derived/cached fields of a snapshot from its serialized json (parse once, pre-build search,
    // count sources). Used by both buildSnap() and loadSnapCache() so every published snapshot is uniform.
    // `tree`: the document s->json was dumped from, when the caller still has it — taken over instead of
    // parsing the 1.3 MB text back (perf 03.11.2026: every build, cache load and re-overlay parsed it twice).
    const umpgw::CatalogFacts catalogFacts;
    umpgw::MediaSamples mediaSamples(gwCacheRoot()/"seek-preview");
    auto localRevision = [](const CatalogSnapshot &snapshot,const std::string &rel) {
        auto revisions=snapshot.projection.find("localRevisions");
        return revisions!=snapshot.projection.end() && revisions->is_object() ? revisions->value(rel,std::string()) : std::string();
    };
    auto applyFileInfo = [&](json &doc,const CatalogSnapshot &snapshot) {
        if (localMediaDir.empty() || !doc.contains("titles")) return;
        auto technical=[&](const std::string &key) -> json {
            auto ref=snapshot.idToRef.find(key);
            if (ref==snapshot.idToRef.end()) return nullptr;
            const auto rev=localRevision(snapshot,ref->second);
            if (rev.empty()) return nullptr;
            return mediaSamples.info(umpgw::MediaSamples::token(std::filesystem::path(localMediaDir)/ref->second,rev));
        };
        for (auto &[id,title]:doc["titles"].items()) {
            auto backing=id;
            if (auto o=snapshot.offers.find(id);o!=snapshot.offers.end() && !o->second.empty()) backing=o->second.front();
            if (!backing.starts_with("local_")) continue;
            if (title.value("type",std::string())=="movie") {
                const auto meta=technical(backing);
                if (!meta.is_object()) continue;
                title["fileInfo"]=meta;
                if (auto ms=meta.value("durationMs",0LL);ms>0) {
                    const auto minutes=(ms+59999)/60000;
                    title["runtimeMin"]=minutes; title["runtime"]=std::to_string(minutes)+" мин"; title["runtimeSource"]="localFile";
                }
            } else if (doc.contains("episodes") && doc["episodes"].contains(id)) {
                for (auto &[season,rows]:doc["episodes"][id].items()) {
                    if (!rows.is_array()) continue;
                    for (auto &row:rows) {
                        auto meta=technical(backing+"|"+season+"|"+std::to_string(row.value("n",0)));
                        if (!meta.is_object()) continue;
                        const auto ms=meta.value("durationMs",0LL);
                        row["fileInfo"]=std::move(meta);
                        if (ms>0) { row["durSec"]=(ms+999)/1000; row["dur"]=std::to_string((ms+59999)/60000)+" мин"; }
                    }
                }
            }
        }
    };
    auto hydrateSnap = [&](const std::shared_ptr<CatalogSnapshot> &s, json *tree = nullptr) {
        if (tree) s->parsed = std::move(*tree);
        else s->parsed = nlohmann::json::parse(s->json, nullptr, /*allow_exceptions=*/false);
        if (s->parsed.is_discarded()) s->parsed = nlohmann::json::object();
        catalogFacts.enrich(s->parsed, recentProgress(1000, {}));
        applyFileInfo(s->parsed,*s);
        s->nativeEpisodeKeys.clear();
        const auto titles = s->parsed.find("titles");
        if (titles != s->parsed.end() && titles->is_object()) {
            for (const auto &[id,title] : titles->items()) {
                if (!title.is_object() || !title.value("sourceEpisodeOrder",false)) continue;
                auto episodes = s->parsed.find("episodes");
                if (episodes != s->parsed.end() && episodes->is_object() && episodes->contains(id))
                    restoreSourceEpisodeMetadata((*episodes)[id]);
                s->nativeEpisodeKeys.insert(id);
                const auto ref = s->idToRef.find(id);
                if (ref != s->idToRef.end() && !ref->second.empty()) {
                    s->nativeEpisodeKeys.insert(ref->second);
                    const auto cat = umpgw::umediaCatKey(ref->second);
                    if (!cat.empty()) s->nativeEpisodeKeys.insert("cat:" + cat);
                }
            }
        }
        s->json = s->parsed.dump();
        // Count true per-adapter contribution: a merged canonical card has source "multi", so credit each
        // of its offers[] sources instead (jellyfin+local for a 2-source film); otherwise the top-level source.
        if (s->parsed.is_object() && s->parsed.contains("titles") && s->parsed["titles"].is_object())
            for (auto &[id, t] : s->parsed["titles"].items()) {
                if (!t.is_object()) continue;
                if (t.contains("offers") && t["offers"].is_array() && !t["offers"].empty()) {
                    for (auto &o : t["offers"])
                        if (o.is_object()) { const std::string os = o.value("source", std::string()); if (!os.empty()) ++s->sourceCounts[os]; }
                } else {
                    const std::string src = t.value("source", std::string());
                    if (!src.empty()) ++s->sourceCounts[src];
                }
            }
        // #33: franchise collections depend only on the title set, so group them ONCE here instead of
        // re-deriving refs + regrouping on every /api/collections request.
        s->collections = json::array();
        if (s->parsed.is_object() && s->parsed.contains("titles") && s->parsed["titles"].is_object()) {
            std::vector<ump::TitleRef> refs;
            for (auto &[id, t] : s->parsed["titles"].items())
                if (t.is_object()) refs.push_back(ump::TitleRef{ id, t.value("title", std::string()),
                                                                 t.value("year", 0), t.value("type", std::string()),
                                                                 t.value("source", std::string()) });
            for (const auto &col : ump::groupCollections(refs))
                s->collections.push_back(json{{"key", col.key}, {"title", col.name}, {"items", col.ids}});
        }
    };

    // What a projection is built FROM: the projection's layout version and every source switched on
    // (the adapters, the config-only shelves, and whether umedia is crawled at all). The week-long cache
    // window below used to look at nothing but AGE, so a gateway upgraded to show something new kept
    // serving the projection its predecessor had cached: YouTube Music went live on 2026-10-16, and the
    // gateway restarted on it went on serving the catalog cached on 10.10 — no «YouTube Music» shelf on
    // «Главная» and an empty «Музыка» tab on the TV, while the adapter itself answered fine. A cache
    // that cannot hold what this gateway would build is stale: still served at once, rebuilt in the
    // background. Bump the version whenever buildUmediaCatalog starts building a different set of
    // shelves or title fields; a newly enabled source is caught by the list on its own.
    // 3: no torrent cards (a title with no umedia/HDD source is available:false) and the «На HDD» shelf;
    // 2: the YouTube Music shelf; 1 = the unstamped caches.
    constexpr int kCatalogProjectionVersion = 3;
    const json projectionNow = [&] {
        std::set<std::string> on;
        for (const auto &a : sources.all()) if (a->enabled()) on.insert(a->id());
        auto envSet = [](const char *k) { const char *v = std::getenv(k); return v && *v; };
        if (!localMediaDir.empty()) on.insert("local");
        if (envSet("UMP_MUSIC_DIR")) on.insert("music");
        if (envSet("UMP_PODCASTS")) on.insert("podcasts");
        if (envSet("UMP_DLNA_URL")) on.insert("dlna");
        if (!(std::getenv("UMP_UMEDIA_SOURCE") && std::string(std::getenv("UMP_UMEDIA_SOURCE")) == "0"))
            on.insert("umedia-crawl");
        json p{{"version", kCatalogProjectionVersion}, {"sources", on}};
        // WHERE the HDD is, too: its cards point at files relative to that folder, so a cache built from
        // another folder (the HDD moved to the network disk, 2026-10-24) names files that are not there.
        if (!localMediaDir.empty()) p["localDir"] = localMediaDir;
        return p;
    }();
    // Whether a cached projection holds everything this gateway would build: the same version, and no
    // source on now that was off back then. A source switched OFF since does not count — its shelf stays
    // until the next rebuild and its cards answer with an error — because insisting on an exact match
    // would also fire for every isolated instance seeded from the real cache with fewer sources on (the
    // smoke test, verification runs) and send each of them crawling umedia for nothing.
    auto projectionCovers = [&](const json &p) {
        if (!p.is_object() || p.value("version", 0) != kCatalogProjectionVersion) return false;
        const json had = p.value("sources", json::array());
        for (const auto &id : projectionNow["sources"])
            if (std::find(had.begin(), had.end(), id) == had.end()) return false;
        if (projectionNow.contains("localDir") && p.value("localDir", std::string()) != projectionNow["localDir"].get<std::string>())
            return false;
        return true;
    };

    // What the umedia film matcher has learned (server/UmediaMatch.h): applied at every build, no request.
    umpgw::UmediaMovieMemo movieMemo((gwCacheRoot() / "umedia_movie_map.json").string());
    std::string catalogCachePath;
    if (umediaCatalogMode) {
        std::filesystem::path base = gwCacheRoot();
        std::error_code ec; std::filesystem::create_directories(base, ec);
        catalogCachePath = (base / "catalog_cache.json").string();
    }
    auto buildSnap = [&](bool includeDisk = true) -> std::shared_ptr<CatalogSnapshot> {
        auto s = std::make_shared<CatalogSnapshot>();
        umpgw::LocalInventory inventory;
        if (includeDisk && !localMediaDir.empty()) {
            mediaDirectory.scanProgress(0);
            inventory = umpgw::scanMediaFiles(localMediaDir,[&](size_t n){ mediaDirectory.scanProgress(n); });
            mediaDirectory.scanEnded(inventory.paths.size(),inventory.error);
            if (!inventory.error.empty()) {
                const auto old=getSnap();
                if (old && old->projection.is_object() && old->projection.value("localFiles",0)>0)
                    throw std::runtime_error("incomplete media scan: " + inventory.error);
                includeDisk=false;
                inventory={};
            }
        }
        json cat = buildUmediaCatalog(*umedia, *jelly, *emby, *plex, *xtream, *tmdb, *subsonic, *webdav, *abs, *ytmusic, httpClient, imdbData, s->idToRef,
                                      s->offers, includeDisk ? localMediaDir : std::string(), epMeta, tconstResolver, catalogFacts, &movieMemo, &inventory);
        s->builtAtMs = nowMs();
        s->ytmusicAtMs = s->builtAtMs;
        s->projection = projectionNow;
        // Which HDD files this catalog holds, for the HDD watch (the count is for /api/health). Not part of
        // projectionCovers: a disk that differs is the watch's business (it rebuilds), not a reason to distrust
        // the cache at startup.
        if (!localMediaDir.empty()) {
            s->projection["localFiles"] = inventory.paths.size();
            s->projection["localSig"] = localScanSig(inventory);
            s->projection["localRevisions"] = inventory.revisions;
            for (const auto &[rel,rev]:inventory.revisions) mediaSamples.add(std::filesystem::path(localMediaDir)/rel,rev);
        }
        hydrateSnap(s, &cat);
        return s;
    };
    std::mutex catalogFileMutex;
    auto writeSnapCache = [&](const std::shared_ptr<const CatalogSnapshot> &s) {
        if (catalogCachePath.empty()) return;
        std::lock_guard disk(catalogFileMutex);
        if (getSnap()!=s) return;
        // {builtAtMs, catalog, idToRef, offers, projection, ytmusicAtMs}, written out by hand in the order
        // json::dump() sorts them: the same text as before, without parsing the snapshot's 1.3 MB back into
        // a tree to nest it (s->json is itself a dump, so it goes in verbatim — no double-escaping).
        //   builtAtMs: so a cached launch can report how old its catalog is; offers: canonical
        //   imdb_<tconst> -> [source ids], needed to resolve merged cards; projection: whether this gateway
        //   would still build the same one; ytmusicAtMs: when its YouTube Music shelf is due again.
        std::string text;
        text.reserve(s->json.size() + 64 * 1024);
        text += "{\"builtAtMs\":"; text += json(s->builtAtMs).dump();
        text += ",\"catalog\":"; text += s->json;
        text += ",\"idToRef\":"; text += json(s->idToRef).dump();
        text += ",\"offers\":"; text += json(s->offers).dump();
        text += ",\"projection\":"; text += s->projection.dump();
        text += ",\"ytmusicAtMs\":"; text += json(s->ytmusicAtMs).dump();
        text += '}';
        // Write a temp file, rotate the prior good cache to .bak, then rename into place (#34). A crash
        // mid-write can't corrupt the live cache, and loadSnapCache falls back to .bak — so a torn write
        // no longer forces a silent ~70s cold rebuild serving an empty catalog meanwhile.
        // A probe, media indexing and an online refresh can finish close together. Keep the
        // live cache in place until its replacement is complete, including on a failed rename.
        std::string previous;
        {
            std::ifstream in(catalogCachePath,std::ios::binary);
            if (in) previous.assign(std::istreambuf_iterator<char>(in), {});
        }
        if (!previous.empty()) {
            const auto prior=json::parse(previous,nullptr,false);
            if (prior.is_object() && prior.contains("catalog")) {
                const auto oldCount=prior.at("catalog").value("titles",json::object()).size();
                const auto newCount=s->parsed.value("titles",json::object()).size();
                if (newCount*2>=oldCount && !ump::writeFileAtomic(catalogCachePath+".bak",previous)) {
                    std::cerr << "warning: could not preserve the previous catalog snapshot" << std::endl;
                    return;
                }
            }
        }
        if (!ump::writeFileAtomic(catalogCachePath,text))
            std::cerr << "warning: could not publish the catalog snapshot" << std::endl;
    };
    auto loadSnapCache = [&]() -> std::shared_ptr<CatalogSnapshot> {
        if (catalogCachePath.empty()) return nullptr;
        // Try the primary cache, then the .bak, parsing+validating each (titles non-empty) before use —
        // an empty/discarded primary recovers from the backup instead of forcing a cold rebuild (#34).
        auto tryLoad = [&](const std::string &p) -> std::shared_ptr<CatalogSnapshot> {
            json c = umpgw::parseJsonFile(p);   // one read, then the parse (JsonFile.h); missing = discarded
            if (c.is_discarded() || !c.is_object() || !c.contains("catalog")) return nullptr;
            auto s = std::make_shared<CatalogSnapshot>();
            try {
            s->idToRef = c.value("idToRef", json::object()).get<std::map<std::string, std::string>>();
            // Bind to a named object first — iterating .items() on a value() temporary would dangle.
            const json offersObj = c.value("offers", json::object());
            for (const auto &[k, v] : offersObj.items())
                if (v.is_array()) { std::vector<std::string> ids; for (const auto &x : v) if (x.is_string()) ids.push_back(x.get<std::string>()); s->offers[k] = ids; }
            s->builtAtMs = c.value("builtAtMs", 0LL);   // 0 == unknown age (cache predates this field)
            if (c.contains("projection")) s->projection = c["projection"];   // absent == written before stamps
            s->ytmusicAtMs = c.value("ytmusicAtMs", s->builtAtMs);   // absent == the shelf came with the build
            json tree = std::move(c["catalog"]);
            hydrateSnap(s, &tree);
            // Integrity: a parseable-but-empty catalog is treated as corrupt so we prefer the backup
            // (or a fresh rebuild) over serving zero titles.
            if (!s->parsed.is_object() || !s->parsed.contains("titles") || !s->parsed["titles"].is_object()
                || s->parsed["titles"].empty()) return nullptr;
            } catch (...) { return nullptr; }
            return s;
        };
        auto s = tryLoad(catalogCachePath);
        if (!s) s = tryLoad(catalogCachePath + ".bak");   // primary missing/corrupt/empty → recover (#34)
        return s;
    };

    // ---- Umedia FULL series index: crawl every series title (the whole russian + foreign buckets
    // plus animation/documentary/realtv) ONCE so the client can fuzzy-search the WHOLE library
    // locally — the projected catalog above is only a small curated subset, so typing a series that
    // isn't in it (e.g. «Сверхъестественное») found nothing while typing. Cached on disk; rebuilt in
    // the background on a cold/stale start. Served via /api/umedia/lookup, and it is what makes an
    // /api/imdb/lookup hit playable (a series absent from it is shown as «нет источника»).
    // One crawled series, compact (perf 03.11.2026, G8): the entry as JSON text — {title, origTitle, year,
    // genres, country, poster, ref, browsable}, parsed again only for the ≤120 hits a search hands out —
    // plus what the searches read from every entry. ~4.9k json objects were ~10 MB of the gateway.
    struct SeriesIdxEntry {
        std::string text;   // the entry object, dumped
        std::string norm;   // lookupNorm(title) [+ ' ' + lookupNorm(origTitle)]
        std::string ref;    // its "ref" (what value("ref", "") read)
        int year = 0;       // its "year" (what value("year", 0) read)
        json obj() const { return json::parse(text, nullptr, false); }
    };
    // The index is published as an immutable snapshot (perf 03.11.2026, G3): a search holds the pointer
    // instead of the mutex, and `byTitle` — lookupNorm(title) and lookupNorm(origTitle) -> rows, the
    // playability cross-ref of /api/imdb/lookup — is built once per crawl. That search rebuilt it on
    // every keystroke, copying each of the ~4.9k entries twice (~25 ms of its ~32).
    struct SeriesIdxSnap {
        std::vector<SeriesIdxEntry> v;
        std::unordered_map<std::string, std::vector<uint32_t>> byTitle;
    };
    std::shared_ptr<const SeriesIdxSnap> seriesIdx = std::make_shared<SeriesIdxSnap>();   // swapped under seriesIdxMutex
    std::mutex seriesIdxMutex;
    auto seriesIdxNow = [&] { std::lock_guard<std::mutex> lk(seriesIdxMutex); return seriesIdx; };
    std::string seriesIdxPath;
    {
        std::filesystem::path base = gwCacheRoot();
        std::error_code ec; std::filesystem::create_directories(base, ec);
        seriesIdxPath = (base / "series_index.json").string();
    }
    // Bumped whenever the CRAWL changes what it is able to see (v2: genre-less full listings, see
    // crawlSeriesIdx). An index an older walk wrote is complete for THAT walk yet still lacks what
    // the new one finds, and the mtime freshness test alone would keep serving it for up to a week
    // — so a stamp older than this forces one refresh. Sidecar next to the index; absent = v1.
    constexpr int kSeriesIdxCrawlVersion = 2;
    const std::string seriesIdxVersionPath = seriesIdxPath + ".crawl_version";
    auto seriesIdxCrawlVersionOnDisk = [&]() -> int {
        std::ifstream f(seriesIdxVersionPath);
        int v = 0;
        return (f && (f >> v)) ? v : 1;
    };
    auto seriesNorm = [](const json &o) {
        std::string n = lookupNorm(o.value("title", std::string()));
        const std::string ot = o.value("origTitle", std::string());
        if (!ot.empty()) { n += ' '; n += lookupNorm(ot); }
        return n;
    };
    // An index being built: entries added one object at a time (the cache load streams them out of the file,
    // so the whole 1.5 MB never exists as one DOM — perf 03.11.2026, G8), then published in one swap.
    struct SeriesIdxBuild {
        std::shared_ptr<SeriesIdxSnap> snap = std::make_shared<SeriesIdxSnap>();
        std::vector<umpgw::CrawlSeriesKey> keys;
    };
    auto addSeriesIdx = [&](SeriesIdxBuild &b, const json &o) {
        const auto ct = o.find("country");
        b.keys.push_back({ o.value("ref", std::string()), o.value("title", std::string()),
                           o.value("origTitle", std::string()), o.value("poster", std::string()),
                           o.value("year", 0),
                           (ct != o.end() && ct->is_string()) ? ct->get<std::string>() : std::string() });
        const uint32_t i = static_cast<uint32_t>(b.snap->v.size());
        std::string tn = lookupNorm(o.value("title", std::string()));
        if (!tn.empty()) b.snap->byTitle[tn].push_back(i);
        std::string on = lookupNorm(o.value("origTitle", std::string()));
        if (!on.empty()) b.snap->byTitle[on].push_back(i);
        b.snap->v.push_back({ o.dump(), seriesNorm(o), o.value("ref", std::string()), o.value("year", 0) });
    };
    auto setSeriesIdx = [&](SeriesIdxBuild &&b) {
        // The tconst resolver keeps its own cat_id-keyed copy (ref -> title/orig/year/poster/country), so
        // a ref resolves with a hash lookup instead of a walk over ~4.9k entries under seriesIdxMutex.
        // The country tells the resolver a Russian-made show from a foreign one dubbed under the same
        // RU title (see TconstResolver in server/EpisodeMeta.h).
        tconstResolver.setCrawl(std::move(b.keys));
        b.snap->v.shrink_to_fit();
        std::lock_guard<std::mutex> lk(seriesIdxMutex); seriesIdx = std::move(b.snap);
    };
    auto loadSeriesIdxCache = [&]() -> bool {
        // The parser callback hands over each element of the top array as it completes and drops it from the
        // result. Same rules as parsing it whole: not one array (or not JSON) = no index; an empty array, or
        // one without a single object = no index; elements that are not objects are skipped.
        std::string text;
        if (!umpgw::readFileText(seriesIdxPath, text)) return false;
        SeriesIdxBuild b;
        size_t elements = 0;
        const json top = json::parse(text, [&](int depth, json::parse_event_t ev, json &parsed) {
            if (depth != 1) return true;
            if (ev == json::parse_event_t::object_end || ev == json::parse_event_t::array_end || ev == json::parse_event_t::value) {
                ++elements;
                if (parsed.is_object()) addSeriesIdx(b, parsed);
                return false;   // not kept in `top`
            }
            return true;
        }, /*allow_exceptions=*/false);
        if (!top.is_array() || elements == 0 || b.snap->v.empty()) return false;
        setSeriesIdx(std::move(b));
        return true;
    };
    // Returns whether THIS attempt produced a usable index — the retry loop below needs to judge the
    // attempt, not the global state (a stale cache loaded at startup made it look like a success).
    auto crawlSeriesIdx = [&]() -> bool {
        std::unordered_map<std::string, json> byId;   // cat_id -> entry (dedupe: a series sits in many buckets)
        // Returns how many series the listing carried, or -1 when it could not be fetched at all —
        // the bucket loop below needs to tell "umedia answered with nothing" from "umedia is down".
        auto addCat = [&](const std::string &ref) -> long {
            auto list = umedia->browse(ref);
            if (!list) return -1;
            long seen = 0;
            for (const auto &r : *list) {
                if (!r.isBrowsable) continue;
                auto p = r.sourceRef.find("cat_id=");
                if (p == std::string::npos) continue;
                std::string id = r.sourceRef.substr(p + 7);
                size_t e = 0; while (e < id.size() && std::isdigit(static_cast<unsigned char>(id[e]))) ++e;
                id.resize(e);
                if (id.empty()) continue;
                ++seen;
                json o;
                o["ref"] = r.sourceRef;
                o["title"] = r.rawTitle;
                if (r.origTitle)  o["origTitle"] = *r.origTitle;
                o["year"] = r.year ? *r.year : 0;
                if (r.posterUrl)  o["poster"] = proxiedPoster(*r.posterUrl);
                if (r.genresCsv)  o["genres"] = *r.genresCsv;
                if (r.country)    o["country"] = *r.country;
                o["browsable"] = true;
                // NOT resolvable from this browse() alone: r.isPlayable on a series' own top-level
                // node is always false by construction (children/season nodes are what's playable).
                // Real playability needs a second per-series browse() — worth it for the ~48-series
                // home catalog, not for this ~4785-entry crawl. Omit the key rather than assert a
                // confident-looking false a future consumer could mistake for "confirmed unplayable".

                auto it = byId.find(id);
                if (it == byId.end()) {
                    byId.emplace(std::move(id), std::move(o));
                } else {
                    // Same cat_id seen in an earlier bucket — merge in anything this bucket adds
                    // (richer metadata / a genre this series wasn't tagged with there) instead of
                    // letting whichever bucket happened to run first win unconditionally.
                    ump::SeriesIdxFields ex{
                        it->second.value("origTitle", std::string()),
                        it->second.value("year", 0),
                        it->second.value("poster", std::string()),
                        it->second.value("genres", std::string()),
                        it->second.value("country", std::string()),
                    };
                    ump::SeriesIdxFields in{
                        o.value("origTitle", std::string()),
                        o.value("year", 0),
                        o.value("poster", std::string()),
                        o.value("genres", std::string()),
                        o.value("country", std::string()),
                    };
                    ump::mergeSeriesIdxFields(ex, in);
                    if (!ex.origTitle.empty()) it->second["origTitle"] = ex.origTitle;
                    if (ex.year)                it->second["year"] = ex.year;
                    if (!ex.poster.empty())     it->second["poster"] = ex.poster;
                    if (!ex.genresCsv.empty())  it->second["genres"] = ex.genresCsv;
                    if (!ex.country.empty())    it->second["country"] = ex.country;
                }
            }
            return seen;
        };
        // The two top-level buckets are read as GENRE-LESS full listings, not genre by genre. The old
        // walk (serials_norussia.xml → &genre=drama, &genre=comedy, …) could only ever see a series
        // umedia filed under a genre the bucket links — and it links no «ужасы» at all, while a fair
        // number of series carry no genre whatsoever. «Отчаянные домохозяйки», «Клан Сопрано»,
        // «Дракула», «Чаки», «Террор», «Солдаты», «Отец Матвей»… (36 series on 2026-08-18) were thus
        // never crawled: the live site had them, /api/imdb/lookup found nothing to cross-ref, and the
        // search dimmed them as «нет источника». searchCat=norussian / searchCat=russian without a
        // genre return the WHOLE bucket in one document (~8.5 MB / ~15 MB) — verified a strict superset
        // of the per-genre union (4851 vs 4815 cat_ids) — and 2 requests instead of ~32 also means far
        // less exposure to umedia's 503 waves. Bump kSeriesIdxCrawlVersion when this walk changes again.
        //
        // A bucket that failed (or came back EMPTY — a whole library never legitimately is) is a
        // failed crawl, whatever the resulting size: with exactly TWO buckets, losing one leaves ~half
        // the series, which lands precisely ON the `new * 2 < prev` boundary of the size test below and
        // slips through as "not degraded".
        int bucketsFailed = 0;
        for (const char *bucket : { "http://umedia.click/modules/tv/serials.php?searchCat=norussian",
                                    "http://umedia.click/modules/tv/serials.php?searchCat=russian" }) {
            if (g_shuttingDown) return false;   // Ctrl+C during a crawl must not wait for the walk
            if (addCat(bucket) <= 0) ++bucketsFailed;
        }
        if (bucketsFailed) {
            std::cout << "Umedia series index: " << bucketsFailed
                      << " of 2 top-level listings failed - keeping the previous index" << std::endl;
            return false;
        }
        for (const char *c : { "animation", "documental", "realtv" })
            addCat(std::string("http://umedia.click/modules/tv/serials.php?searchCat=") + c);
        // MONOTONIC, like poster_memo: a crawl that came back (near-)empty is a failed crawl —
        // umedia 503-rate-limits and flaps — NOT a statement that the site has no series. Replacing
        // the live index with it killed continue-card titles and search playability for the whole
        // session, and caching it destroyed the on-disk index (a 1.4 MB file became "[]"), so even a
        // RESTART couldn't recover without a lucky re-crawl. Keep the old state in both places.
        // Reject a DEGRADED crawl, not merely a tiny one. The old test was absolute (< 50), so a
        // 503-wave that still yielded ~300 of 4810 series sailed through, overwrote the index, and
        // — because the write refreshes the mtime — made idxFresh true for the next 168 h: no
        // restart could recover it. Same relative criterion writeSnapCache uses for the catalog
        // (`new * 2 < prev`), and the same behaviour when there is nothing to compare against, so
        // the very first crawl on a clean install is never blocked.
        size_t prevN = 0;
        prevN = seriesIdxNow()->v.size();
        // BOTH tests, not one instead of the other. The relative one catches "we used to have 4810 and
        // now have 300"; the absolute floor still catches the case the relative one cannot see — a
        // clean install (prevN == 0) where a 503 wave yields a handful of series and there is no
        // previous size to compare against. Dropping the floor when the relative test was added would
        // have let a first crawl enshrine 3 series as the index, complete with a fresh mtime that
        // suppresses re-crawling for a week.
        constexpr size_t kMinPlausibleIndex = 50;
        if (byId.size() < kMinPlausibleIndex || (prevN && byId.size() * 2 < prevN)) {
            std::cout << "Umedia series index: crawl returned " << byId.size()
                      << " series vs " << prevN
                      << " known - keeping the previous index (site down/rate-limited?)" << std::endl;
            return false;
        }
        json arr = json::array();
        SeriesIdxBuild built;
        for (auto &[k, o] : byId) { addSeriesIdx(built, o); arr.push_back(std::move(o)); }
        setSeriesIdx(std::move(built));
        // `if (of)` only checked that the file OPENED — a write cut short by a full disk still got
        // renamed over a good index, and the next start then found a 59k-entry index that parses to
        // nothing: no search, no chart covers, no continue-card titles, recoverable only by a lucky
        // re-crawl. writeFileAtomic verifies after close(), where the flush actually happens.
        if (!ump::writeFileAtomic(seriesIdxPath, arr.dump()))
            std::cerr << "warning: could not write " << seriesIdxPath
                      << " — keeping the previous series index" << std::endl;
        else if (!ump::writeFileAtomic(seriesIdxVersionPath, std::to_string(kSeriesIdxCrawlVersion)))
            std::cerr << "warning: could not write " << seriesIdxVersionPath
                      << " — the next start will re-crawl once more" << std::endl;   // harmless, just wasteful
        std::cout << "Umedia series index: " << arr.size() << " series crawled + cached" << std::endl;
        return true;
    };
    // ---- start-up loads, side by side (perf 03.11.2026, G7): the umedia series index cache, the full IMDb
    // series index and the catalog cache are three independent files (~1.5, 4.5 and 1.3 MB, ~0.1 s of parsing
    // each), read one after the other until now. They load in parallel; each result is still taken, and
    // printed, where it always was.
    // ---- FULL IMDb series search index (data/series_index.json, built by tools/build_series_index.py):
    // one row per rated tvSeries/tvMiniSeries (~59k) with its Russian + original title, year, IMDb
    // rating and genres. This — not the few-thousand umedia crawl above — is the corpus the in-app
    // "find any series" box searches: the user types a name and we match the WHOLE IMDb series
    // catalogue. Posters are backfilled client-side from TMDB by the tconst; a title that ALSO exists
    // in the umedia crawl is handed back with a directly-playable umedia ref, otherwise it's returned
    // as a discovery card (found + rated, but not playable here). Loaded at startup (a ~4 MB local
    // read), independent of UMP_UMEDIA_CATALOG so search works even without the crawl.
    // Streamed into a compact store (server/ImdbSeriesIndex.h): no DOM, one arena — ~35 MB -> ~10 MB.
    umpgw::ImdbSeriesIndex imdbSeriesIdx;
    // UMP_IMDB_SERIES_INDEX overrides the cwd-relative lookup (a test seeds a tiny index that way;
    // an install can keep the data elsewhere). Set → that path only, no fallback to the repo copy.
    std::vector<std::string> imdbIdxCandidates;
    if (const char *p = std::getenv("UMP_IMDB_SERIES_INDEX"); p && *p) imdbIdxCandidates = { p };
    else imdbIdxCandidates = { "data/series_index.json", "../data/series_index.json", "../../data/series_index.json" };
    auto imdbSeriesLoad = std::async(std::launch::async, [&imdbSeriesIdx, &imdbIdxCandidates] {
        return imdbSeriesIdx.load(imdbIdxCandidates);   // the file that answered, "" = none
    });
    std::future<std::shared_ptr<CatalogSnapshot>> snapCacheLoad;
    if (umediaCatalogMode) snapCacheLoad = std::async(std::launch::async, loadSnapCache);

    std::thread seriesIdxThread;
    if (umediaCatalogMode) {
        bool idxFresh = false;
        if (loadSeriesIdxCache()) {
            // Same reasoning as the catalog rebuild above: this crawl also ran on EVERY start, so a
            // handful of gateway restarts in an evening meant a handful of full sweeps of umedia.
            // The index changes at the pace new series appear — a day-old copy is fine.
            std::error_code ec;
            const auto age = std::filesystem::last_write_time(seriesIdxPath, ec);
            if (!ec) {
                const auto ageH = std::chrono::duration_cast<std::chrono::hours>(
                                      std::filesystem::file_time_type::clock::now() - age).count();
                const char *e = std::getenv("UMP_SERIES_IDX_MAX_AGE_H");
                idxFresh = ageH < (e ? std::atoi(e) : 168);   // a week, same reasoning as the catalog
                // Fresh by age but written by an older crawl walk (see kSeriesIdxCrawlVersion): it
                // lacks what the current walk sees, so refresh it once — the stale copy still serves
                // meanwhile, exactly like an age-expired one.
                const int diskVer = seriesIdxCrawlVersionOnDisk();
                const bool oldWalk = diskVer < kSeriesIdxCrawlVersion;
                if (oldWalk) idxFresh = false;

                std::cout << "Umedia series index: " << seriesIdxNow()->v.size() << " loaded from cache ("
                          << ageH << " h old" << (oldWalk ? ", crawl v" + std::to_string(diskVer) : std::string())
                          << ")" << (idxFresh ? ", crawl skipped" : ", refreshing") << std::endl;
            } else {
                std::cout << "Umedia series index: " << seriesIdxNow()->v.size() << " loaded from cache" << std::endl;
            }
        }
        // Only crawl umedia.click when the umedia source is enabled. UMP_UMEDIA_SOURCE=0 is the
        // "no umedia network at all" mode (own-library setups + deterministic tests): keep whatever
        // the cache loaded, but never hit the network — mirrors buildUmediaCatalog's umediaSrc gate.
        const bool umediaSrc = !(std::getenv("UMP_UMEDIA_SOURCE") &&
                                 std::string(std::getenv("UMP_UMEDIA_SOURCE")) == "0");
        if (umediaSrc && !idxFresh)
            seriesIdxThread = std::thread([&] {
                // umedia rate-limits in waves (503s for a minute, then fine): a start that lands in
                // one used to leave this process index-less for its whole life. Retry a few times,
                // spaced out; stop as soon as an attempt actually succeeds.
                for (int attempt = 0; attempt < 3; ++attempt) {
                    if (attempt > 0) {
                        for (int t = 0; t < 90 && !g_shuttingDown; ++t)
                            std::this_thread::sleep_for(std::chrono::seconds(1));
                        if (g_shuttingDown) return;
                    }
                    bool ok = false;
                    try { ok = crawlSeriesIdx(); }
                    catch (const std::exception &ex) { std::cerr << "warning: series index crawl failed: " << ex.what() << std::endl; }
                    catch (...) { std::cerr << "warning: series index crawl failed (unknown)" << std::endl; }
                    // Judge THIS attempt. The old exit test was "is the index non-empty?", which a
                    // stale cache loaded at startup already satisfied — so the retry that exists for
                    // exactly that case (umedia 503-ing in waves) gave up after one try.
                    if (ok) return;
                }
            });
    }

    memMark("umedia series index");
    // The full IMDb series index (imdbSeriesLoad, started above).
    if (const std::string from = imdbSeriesLoad.get(); !from.empty())
        std::cout << "IMDb series search index: " << imdbSeriesIdx.size() << " series loaded from " << from << std::endl;
    if (imdbSeriesIdx.empty())
        std::cerr << "warning: data/series_index.json not found — full-IMDb series search disabled "
                     "(run tools/build_series_index.py)\n";
    tconstResolver.setImdbShared(imdbSeriesIdx.arena(), imdbSeriesIdx.rows());
    memMark("imdb series index");

    // The background rebuild runs on this thread; it's joined after server.listen() returns so its
    // [&]-captured main() locals (adapters, imdbData, dirs) stay alive for its whole run — no detach
    // use-after-free. A throw inside is contained (a stale cache keeps serving; it doesn't crash the
    // process). buildUmediaCatalog only touches per-call-stateless adapters, so it's safe alongside
    // concurrent request handlers.
    // The IMDb ratings (imdbLoad, started near the top): the catalog builds below read them.
    for (const auto &l : imdbLoad.get()) std::cout << l << std::endl;
    if (!imdbData.indexLoaded())
        std::cerr << "warning: IMDb index not found — ratings will be hidden\n";
    memMark("imdb index");

    std::thread rebuildThread;
    if (umediaCatalogMode) {
        auto cached = snapCacheLoad.get();   // loadSnapCache(), started above
        // A restart used to mean a full live crawl of umedia, every time, however fresh the cache
        // was — the single biggest load we put on that site, and it rate-limits in waves, which the
        // user sees as «видео недоступно».
        //
        // The window is a WEEK on purpose. Nothing you actually watch depends on this crawl:
        // /api/umedia/series browses the show live when a title is opened (so new episodes appear
        // immediately), and /api/streams resolves the playable URL live too. The crawl only
        // maintains the browse projection — WHICH titles exist and their covers — so a stale one
        // costs you "new arrivals show up late", nothing more. UMP_CATALOG_MAX_AGE_H overrides it
        // (0 = the old always-rebuild behaviour); POST /api/catalog/rebuild still forces one.
        //
        // Age alone is not enough, though: a cache that misses what THIS gateway would build (an
        // upgrade that added a shelf, a source switched on since) is stale however young it is —
        // see projectionNow.
        const long long catalogMaxAgeMs = [] {
            const char *e = std::getenv("UMP_CATALOG_MAX_AGE_H");
            const double h = e ? std::atof(e) : 168.0;   // 7 days
            return static_cast<long long>(h * 3600.0 * 1000.0);
        }();
        const bool sameProjection = cached && projectionCovers(cached->projection);
        const bool cacheFresh = cached && sameProjection && cached->builtAtMs > 0 && catalogMaxAgeMs > 0
                             && nowMs() - cached->builtAtMs < catalogMaxAgeMs;
        if (cacheFresh) {
            publishSnap(cached);
            const long long ageMin = (nowMs() - cached->builtAtMs) / 60000;
            setRebuild("skipped: cache " + std::to_string(ageMin) + " min old");
            std::cout << "Serving cached catalog (" << cached->json.size() << " bytes, " << ageMin
                      << " min old); skipping the live crawl (umedia rate-limits us otherwise)"
                      << std::endl;
        } else if (cached) {
            publishSnap(cached);
            std::cout << "Serving cached catalog (" << cached->json.size()
                      << " bytes); rebuilding live in the background";
            if (!sameProjection)
                std::cout << " - it was built from a different projection ("
                          << (cached->projection.is_null() ? std::string("unstamped") : cached->projection.dump())
                          << ", this gateway builds " << projectionNow.dump() << ")";
            std::cout << "..." << std::endl;
            // Hold the rebuild guard for the whole warmup build so a POST /api/catalog/rebuild (or
            // /api/library/scan?rebuild=1) that arrives while we're still building gets a clean 409
            // instead of spawning a SECOND concurrent buildSnap() — which would race this thread on the
            // shared first_seen.json and the writeSnapCache temp+rename rotation (no per-thread tmp name).
            rebuilding.store(true);
            setRebuild("running");
            rebuildThread = std::thread([&] {
                try {
                    auto fresh = buildSnap();
                    publishSnap(fresh);
                    writeSnapCache(fresh);
                    setRebuild("ok");
                    std::cout << "Live catalog rebuilt + cached (" << fresh->idToRef.size() << " refs)" << std::endl;
                } catch (const std::exception &ex) {
                    setRebuild(std::string("failed: ") + ex.what());
                    std::cerr << "warning: background catalog rebuild failed: " << ex.what() << std::endl;
                } catch (...) {
                    setRebuild("failed: unknown");
                    std::cerr << "warning: background catalog rebuild failed (unknown)" << std::endl;
                }
                rebuilding.store(false);   // warmup done — manual rebuilds may now proceed
            });
        } else {
            // HTTP can accept requests against the last cached catalog even if SMB blocks.
            // On a first launch the client retries the catalog while the history and remote already work.
            auto firstBuild = [&] {
                try {
                    auto fresh = buildSnap(localMediaDir.empty() || mediaDirectory.status().value("state", std::string()) == "ready");
                    publishSnap(fresh);
                    writeSnapCache(fresh);
                    setRebuild("ok");
                    std::cout << "Umedia catalog ready (" << fresh->json.size() << " bytes, "
                              << fresh->idToRef.size() << " titles)" << std::endl;
                } catch (const std::exception &ex) {
                    setRebuild(std::string("failed: ") + ex.what());
                    std::cerr << "warning: catalog build failed, serving empty catalog: " << ex.what() << std::endl;
                }
                rebuilding.store(false);
            };
            rebuilding.store(true);
            setRebuild("running");
            rebuildThread = std::thread(firstBuild);
        }
    }

    memMark("catalog snapshot");
    // ---- episode-meta filler: the catalog's series, fetched once in the background -------------
    // /api/catalog serves the snapshot's JSON verbatim, episode rows included, and those rows are
    // overlaid at BUILD time — so a series whose names/stills arrive later would keep umedia's
    // "s01e01" labels until the next rebuild, which the week-long cache window makes rare. On every
    // publish: ask the store for every catalog series (the 20 chart fillers outside the seed and the
    // 25 userial_* cards via the resolver — 45 of 85 series had no frame at all on 2026-09-23), wait
    // for the background lane to drain, re-overlay the snapshot and publish it again if anything
    // changed. Transient failures (relay down) get up to three more passes, ten minutes apart.
    // 1 = re-published, 0 = nothing changed, -1 = busy (a build is running).
    auto reoverlaySnap = [&]() -> int {
        // The `rebuilding` guard also serialises writeSnapCache (fixed temp name). Busy = a build is
        // running; ITS publish normally wakes this filler again, and the caller retries in case the
        // build fails without publishing.
        bool expected = false;
        if (!rebuilding.compare_exchange_strong(expected, true)) return -1;
        int published = 0;
        try {
            const auto cur = getSnap();
            if (cur->parsed.is_object() && cur->parsed.contains("titles")) {
                json doc = cur->parsed;
                overlayCatalogEpisodes(doc, epMeta, tconstResolver, cur->idToRef);
                applyFileInfo(doc,*cur);
                std::string text = doc.dump();
                if (text != cur->json) {
                    auto s = std::make_shared<CatalogSnapshot>();
                    s->json = std::move(text);
                    s->builtAtMs = cur->builtAtMs;   // still the crawl's age: this is not a rebuild
                    s->projection = cur->projection;   // …nor a new projection: a stale one must stay stale
                    s->ytmusicAtMs = cur->ytmusicAtMs;
                    s->idToRef = cur->idToRef;
                    s->offers = cur->offers;
                    hydrateSnap(s, &doc);
                    bool swapped = false;
                    {   // compare-and-swap: never replace a snapshot published after `cur` was taken
                        std::lock_guard<std::mutex> lk(snapMutex);
                        if (snap == cur) { snap = s; swapped = true; }
                    }
                    if (swapped) { writeSnapCache(s); published = 1; }
                }
            }
        } catch (const std::exception &ex) {
            std::cerr << "warning: episode-meta re-overlay failed: " << ex.what() << std::endl;
        } catch (...) {}
        rebuilding.store(false);
        return published;
    };
    std::thread epFillThread;
    if (umediaCatalogMode && epMeta.canFetch()) {
        epFillThread = std::thread([&] {
            int retriesLeft = 0;
            for (;;) {
                {
                    std::unique_lock<std::mutex> lk(epFillMu);
                    if (retriesLeft > 0)
                        epFillCv.wait_for(lk, std::chrono::minutes(10), [&] { return epFillStop || epFillWanted; });
                    else
                        epFillCv.wait(lk, [&] { return epFillStop || epFillWanted; });
                    if (epFillStop) return;
                    if (epFillWanted) { epFillWanted = false; retriesLeft = 3; }
                    else --retriesLeft;
                }
                const auto sp = getSnap();
                std::vector<std::string> tcs;
                std::unordered_set<std::string> seen;
                // Start with the shows the household is continuing. Ask for the actual
                // season (including its next episode) before the low-priority catalog walk.
                if (sp->parsed.contains("titles")) {
                    const auto &titles = sp->parsed.at("titles");
                    std::set<std::pair<std::string,int>> seasons;
                    for (const auto &row : recentProgress(60, {})) {
                        if (row.s <= 0 || row.e <= 0 || sp->usesSourceEpisodes(row.id)) continue;
                        const auto t = titles.find(row.id);
                        const auto tc = t == titles.end() ? progressImdb.get(row.id) :
                                        tconstForCatalogTitle(tconstResolver, row.id, *t, sp->idToRef);
                        if (!umpgw::isTconst(tc) || !seasons.emplace(tc, row.s).second) continue;
                        if (epMeta.needs(tc, row.s, row.e + 1)) epMeta.ensureAsync(tc, row.s, row.e + 1);
                        if (t != titles.end() && row.s < t->value("seasons",0) && ump::watchedAt(row.positionMs,row.durationMs)) {
                            const auto episodes = epMeta.season(tc,row.s);
                            int last = episodes.empty() ? 0 : episodes.back().value("n",0);
                            if (sp->parsed.contains("episodes") && sp->parsed["episodes"].contains(row.id)) {
                                const auto &tree = sp->parsed["episodes"][row.id];
                                const auto listed = tree.find(std::to_string(row.s));
                                if (listed != tree.end() && listed->is_array())
                                    for (const auto &ep : *listed) last = std::max(last,ep.value("n",0));
                            }
                            if (last == row.e && epMeta.needs(tc, row.s + 1, 1))
                                epMeta.ensureAsync(tc, row.s + 1, 1);
                        }
                        if (seen.insert(tc).second) tcs.push_back(tc);
                    }
                }
                if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object())
                    for (const auto &[id, t] : sp->parsed["titles"].items()) {
                        if (!t.is_object() || t.value("type", std::string()) != "series") continue;
                        if (t.value("sourceEpisodeOrder",false)) continue;
                        const std::string tc = tconstForCatalogTitle(tconstResolver, id, t, sp->idToRef);
                        if (umpgw::isTconst(tc) && seen.insert(tc).second) tcs.push_back(tc);
                    }
                if (tcs.empty()) continue;
                std::vector<std::shared_future<umpgw::EpisodeMetaStore::Outcome>> futs;
                futs.reserve(tcs.size());
                for (const auto &tc : tcs) futs.push_back(epMeta.ensureAsync(tc, 0));
                using O = umpgw::EpisodeMetaStore::Outcome;
                int ok = 0, none = 0, failed = 0;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(20);
                for (auto &f : futs) {
                    while (f.wait_for(std::chrono::seconds(1)) != std::future_status::ready) {
                        if (g_shuttingDown.load() || std::chrono::steady_clock::now() > deadline) break;
                        std::lock_guard<std::mutex> lk(epFillMu);
                        if (epFillStop) break;
                    }
                    if (f.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++failed; continue; }
                    const O o = f.get();
                    if (o == O::Ok) ++ok; else if (o == O::NotFound) ++none; else ++failed;
                }
                if (g_shuttingDown.load()) return;
                const int republished = reoverlaySnap();
                std::cout << "Episode meta: catalog pass - " << tcs.size() << " series (" << ok << " ok, "
                          << none << " not on TMDB, " << failed << " failed)"
                          << (republished > 0 ? "; catalog re-published with the new names/stills"
                              : republished < 0 ? "; a catalog build is running - re-overlay after it" : "")
                          << std::endl;
                if (republished < 0) retriesLeft = std::max(retriesLeft, 1);   // re-overlay once the build is done
                else if (failed == 0) retriesLeft = 0;                          // settled until the next publish
            }
        });
    }

    // What the age-rating pass asks about: every catalog title its source left unrated, by tconst (a
    // series without an imdbId resolved the way the episode filler above does it). Children's genres
    // first — they are what the kids list waits on; the rest only feeds the adult cap.
    ageRatings.setSource([&] {
        std::vector<umpgw::AgeRatingStore::Want> out, later;
        const auto sp = getSnap();
        if (!sp->parsed.is_object() || !sp->parsed.contains("titles") || !sp->parsed["titles"].is_object()) return out;
        for (const auto &[id, t] : sp->parsed["titles"].items()) {
            if (!t.is_object() || umpgw::ageFromLabel(t.value("age", std::string())) >= 0) continue;
            const bool tv = t.value("type", std::string()) == "series";
            std::string tc = t.value("imdbId", std::string());
            if (!umpgw::isTconst(tc) && tv) tc = tconstForCatalogTitle(tconstResolver, id, t, sp->idToRef);
            if (umpgw::isTconst(tc))
                (umpgw::kidsGenre(t.value("genres", json())) ? out : later).push_back({id, tc, tv});
        }
        out.insert(out.end(), later.begin(), later.end());
        return out;
    });
    if (umediaCatalogMode) ageRatings.start();

    // ---- Hybrid recommendation pool & viewer state (server/Recommendations.h + RecMetaStore.h) --------
    // Expands the candidate pool from the snapshot video titles to include quality-screened
    // playable Umedia series from series_index.json (cached once per seriesIdx swap) and recovers metadata
    // for off-catalog watched titles (search-opened series, WatchSessions, direct CDN movie URLs).
    struct SeriesPoolSnap {
        std::weak_ptr<const SeriesIdxSnap> sourceIdx;
        uint64_t rev = 0;
        std::vector<umpgw::RecItem> items;                                // quality-screened playable candidates
        std::unordered_map<std::string, size_t> byId;                     // ref -> index in items
        std::unordered_map<std::string, umpgw::RecItem> allByCatKey;      // every crawled series by cat_id (history recovery)
    };
    std::mutex seriesPoolMu;
    std::shared_ptr<const SeriesPoolSnap> seriesPoolCached = std::make_shared<SeriesPoolSnap>();
    std::atomic<uint64_t> seriesPoolSeq{0};

    // Compact lookup of IMDb chart items by tconst (genres/year/rating for off-catalog watched movies
    // even before RecMetaStore finishes warming up from TMDB).
    std::unordered_map<std::string, const ump::ImdbChartItem *> chartItemByTc;
    for (const auto &ch : imdbData.charts())
        for (const auto &ci : ch.items)
            if (!ci.tconst.empty()) chartItemByTc.try_emplace(ci.tconst, &ci);
    std::unordered_map<std::string, size_t> imdbSeriesRowByTc;
    for (size_t i = 0; i < imdbSeriesIdx.size(); ++i)
        imdbSeriesRowByTc.try_emplace(std::string(imdbSeriesIdx.at(i).tconst), i);

    auto getSeriesPool = [&]() -> std::shared_ptr<const SeriesPoolSnap> {
        const auto curIdx = seriesIdxNow();
        {
            std::lock_guard<std::mutex> lk(seriesPoolMu);
            if (seriesPoolCached && seriesPoolCached->sourceIdx.lock() == curIdx && (curIdx->v.empty() || seriesPoolCached->rev > 0))
                return seriesPoolCached;
        }
        auto built = std::make_shared<SeriesPoolSnap>();
        built->sourceIdx = curIdx;
        built->rev = seriesPoolSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
        built->allByCatKey.reserve(curIdx->v.size());
        for (const auto &entry : curIdx->v) {
            const json o = entry.obj();
            if (!o.is_object()) continue;
            umpgw::RecItem it;
            it.id = o.value("ref", std::string());
            if (it.id.empty()) continue;
            it.title = o.value("title", std::string());
            it.origTitle = o.value("origTitle", std::string());
            it.year = o.value("year", 0);
            it.poster = o.value("poster", std::string());
            it.country = o.value("country", std::string());
            it.type = "series";
            it.available = true;
            it.fromSeriesIndex = true;
            if (o.contains("genres") && o["genres"].is_string())
                it.genres = umpgw::splitGenreCsv(o["genres"].get<std::string>());
            it.catKey = umpgw::recCatIdKey(it.id);

            // Resolve IMDb tconst + rating/votes locally (zero network).
            std::string tc = tconstResolver.forTitle(it.title, it.origTitle, it.year, it.country);
            if (!umpgw::isTconst(tc)) {
                if (auto r = imdbData.lookup(it.title, it.origTitle, it.year)) {
                    tc = r->tconst;
                    it.imdb = r->rating;
                    it.votes = static_cast<double>(r->votes);
                }
            }
            if (umpgw::isTconst(tc)) {
                it.tconst = tc;
                if (it.imdb <= 0.0) {
                    if (auto r = imdbData.ratingByTconst(tc)) {
                        it.imdb = r->rating;
                        it.votes = static_cast<double>(r->votes);
                    }
                }
                if (auto sr = imdbSeriesRowByTc.find(tc); sr != imdbSeriesRowByTc.end()) {
                    const auto v = imdbSeriesIdx.at(sr->second);
                    if (it.imdb <= 0.0 && v.rating > 0.0) it.imdb = v.rating;
                    if (it.genres.empty() && !v.genres.empty())
                        it.genres = umpgw::splitGenreCsv(std::string(v.genres));
                    if (it.origTitle.empty() && !v.orig.empty()) it.origTitle = std::string(v.orig);
                }
            }
            umpgw::finalizeItemKeys(it);

            if (!it.catKey.empty()) built->allByCatKey.try_emplace(it.catKey, it);
            // Candidate pool quality screen: must have poster, cat_id, genres, and solid IMDb signal.
            const bool qualityOk = !it.poster.empty() && !it.title.empty() && !it.catKey.empty() && !it.genres.empty()
                                && ((it.imdb >= 6.5 && it.votes >= 1500.0) || (it.imdb >= 7.2 && it.votes == 0.0));
            if (qualityOk) built->items.push_back(std::move(it));
        }
        std::sort(built->items.begin(), built->items.end(), [](const umpgw::RecItem &a, const umpgw::RecItem &b) {
            const double sa = umpgw::recBayesImdb(a.imdb, a.votes) + std::log10(a.votes + 10.0) * 0.12;
            const double sb = umpgw::recBayesImdb(b.imdb, b.votes) + std::log10(b.votes + 10.0) * 0.12;
            if (std::abs(sa - sb) > 1e-6) return sa > sb;
            return a.id < b.id;
        });
        for (size_t i = 0; i < built->items.size(); ++i) built->byId.emplace(built->items[i].id, i);
        std::lock_guard<std::mutex> lk(seriesPoolMu);
        seriesPoolCached = built;
        return built;
    };

    // Map a viewer profile name ("Зритель", "", registered id/name) to its ViewerLibrary storage key
    // (mirrors syncViewerLibrary's mapping so the default viewer's watchlist and dismissals stored under "" are read).
    auto libraryProfileOf = [&](const std::string &prof) -> std::string {
        if (prof.empty()) return std::string();
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            for (const auto &p : profiles) {
                if (!p.is_object()) continue;
                if (p.value("id", std::string()) == prof || p.value("name", std::string()) == prof)
                    return p.value("id", std::string());
            }
        }
        if (prof == "Зритель") return std::string();
        return prof;
    };

    struct CollectedViewerState {
        std::vector<umpgw::ViewerSignal> signals;
        std::set<std::string> excludeIds;
        std::set<std::string> excludeTconsts;
        std::set<std::string> excludeCatKeys;
    };

    auto resolveHistoryItem = [&](const std::string &id, const json &titles,
                                  const SeriesPoolSnap &pool,
                                  const umpgw::RecFeatureSnapshot *meta,
                                  const std::string &hintTitle, const std::string &hintImdb,
                                  int hintYear, const std::string &hintType) -> umpgw::RecItem {
        umpgw::RecItem it;
        bool fromCatalog = false;
        if (titles.is_object() && titles.contains(id) && titles[id].is_object()) {
            it = umpgw::recItemFromCatalogJson(id, titles[id], meta);
            fromCatalog = true;
        }
        const std::string ck = umpgw::recCatIdKey(id);
        if (!fromCatalog && !ck.empty()) {
            if (auto si = pool.allByCatKey.find(ck); si != pool.allByCatKey.end()) {
                it = si->second;
                it.id = id;
                it.fromSeriesIndex = false;
            }
        }
        if (it.id.empty()) it.id = id;
        if (it.catKey.empty()) it.catKey = ck;

        // Direct CDN movie URL hint (".../Фантастика/Я, робот 2004 HD 720p FD.mkv").
        if (it.title.empty()) {
            const auto cdn = umpgw::parseCdnFilmHint(id);
            if (cdn.valid()) {
                it.title = cdn.title;
                if (it.year <= 0) it.year = cdn.year;
                if (!cdn.genre.empty()) umpgw::addUniqueGenre(it.genres, cdn.genre);
                if (it.type.empty()) it.type = "movie";
            }
        }
        // Merge hints from WatchSessions & ProgressImdbIds.
        if (it.title.empty() && !hintTitle.empty()) it.title = hintTitle;
        if (it.year <= 0 && hintYear > 0) it.year = hintYear;
        if (it.type.empty() && !hintType.empty()) it.type = hintType;
        if (it.tconst.empty() && umpgw::isTconst(hintImdb)) it.tconst = hintImdb;
        if (it.tconst.empty()) {
            const std::string pTc = progressImdb.get(id);
            if (umpgw::isTconst(pTc)) it.tconst = pTc;
        }
        if (it.tconst.empty() && id.rfind("imdb_tt", 0) == 0) it.tconst = id.substr(5);
        if (it.tconst.empty() && !it.title.empty()) {
            if (it.type == "series") {
                const std::string tc = tconstResolver.forTitle(it.title, it.origTitle, it.year, it.country);
                if (umpgw::isTconst(tc)) it.tconst = tc;
            }
            if (it.tconst.empty() && it.year > 0) {
                if (auto r = imdbData.lookup(it.title, it.origTitle, it.year)) {
                    it.tconst = r->tconst;
                    if (it.imdb <= 0.0) { it.imdb = r->rating; it.votes = static_cast<double>(r->votes); }
                }
            }
        }
        // If we resolved a tconst whose canonical imdb_<tc> card lives in catalog, enrich from it.
        if (!fromCatalog && !it.tconst.empty() && titles.is_object()) {
            const std::string cid = "imdb_" + it.tconst;
            if (titles.contains(cid) && titles[cid].is_object()) {
                const umpgw::RecItem c = umpgw::recItemFromCatalogJson(cid, titles[cid], meta);
                if (it.title.empty()) it.title = c.title;
                if (it.origTitle.empty()) it.origTitle = c.origTitle;
                if (it.year <= 0) it.year = c.year;
                if (it.type.empty()) it.type = c.type;
                if (it.imdb <= 0.0) { it.imdb = c.imdb; it.votes = c.votes; }
                for (const auto &g : c.genres) umpgw::addUniqueGenre(it.genres, g);
            }
        }
        // Fill genres/year/title from local IMDb charts or IMDb series index if still missing.
        if (!it.tconst.empty()) {
            if (auto ci = chartItemByTc.find(it.tconst); ci != chartItemByTc.end()) {
                if (it.title.empty()) it.title = ci->second->title;
                if (it.origTitle.empty()) it.origTitle = ci->second->orig;
                if (it.year <= 0) it.year = ci->second->year;
                if (it.type.empty()) it.type = ci->second->type;
                if (it.imdb <= 0.0) { it.imdb = ci->second->rating; it.votes = static_cast<double>(ci->second->votes); }
                for (const auto &g : ci->second->genres) umpgw::addUniqueGenre(it.genres, g);
            }
            if (auto sr = imdbSeriesRowByTc.find(it.tconst); sr != imdbSeriesRowByTc.end()) {
                const auto v = imdbSeriesIdx.at(sr->second);
                if (it.title.empty()) it.title = std::string(v.title);
                if (it.origTitle.empty()) it.origTitle = std::string(v.orig);
                if (it.year <= 0) it.year = v.year;
                if (it.type.empty()) it.type = "series";
                if (it.imdb <= 0.0) it.imdb = v.rating;
                if (!v.genres.empty())
                    for (const auto &g : umpgw::splitGenreCsv(std::string(v.genres)))
                        umpgw::addUniqueGenre(it.genres, g);
            }
        }
        umpgw::finalizeItemKeys(it);
        umpgw::applyTmdbFeatures(it, meta);
        return it;
    };

    auto collectViewerState = [&](const std::string &prof, const json &titles,
                                  const SeriesPoolSnap &pool,
                                  const umpgw::RecFeatureSnapshot *meta) -> CollectedViewerState {
        CollectedViewerState st;
        const long long now = nowMs();

        struct Agg {
            std::string repId;
            std::set<std::string> rawIds;
            std::set<std::pair<int, int>> touchedEps;
            std::set<std::pair<int, int>> finishedEps;
            double maxProgress = 0.0;
            long long latestMs = 0;
            long long watchedMs = 0;
            bool isSeriesHint = false;
            std::string hintTitle, hintImdb, hintType;
            int hintYear = 0;
        };
        std::map<std::string, Agg> byKey;
        auto isNonVideoId = [&](const std::string &id) {
            if (id.empty() || id.rfind("ytv_", 0) == 0 || id.rfind("ytm_", 0) == 0) return true;
            if (titles.is_object() && titles.contains(id) && titles[id].is_object()
                && umpgw::isAudioSource(titles[id].value("source", std::string()))) return true;
            return false;
        };
        auto canonicalBucket = [&](const std::string &id, const std::string &hintImdb) -> std::string {
            std::string tc = umpgw::isTconst(hintImdb) ? hintImdb : std::string();
            if (tc.empty() && id.rfind("imdb_tt", 0) == 0) tc = id.substr(5);
            if (tc.empty() && titles.is_object() && titles.contains(id) && titles[id].is_object())
                tc = titles[id].value("imdbId", std::string());
            if (tc.empty()) tc = progressImdb.get(id);
            if (umpgw::isTconst(tc)) return "tc:" + tc;
            const std::string ck = umpgw::recCatIdKey(id);
            if (!ck.empty()) {
                if (auto si = pool.allByCatKey.find(ck); si != pool.allByCatKey.end() && umpgw::isTconst(si->second.tconst))
                    return "tc:" + si->second.tconst;
                return "cat:" + ck;
            }
            return "id:" + id;
        };

        // 1. ProgressStore (ALL records for this profile, never truncated at 24/48).
        for (const auto &p : recentProgress(-1, prof)) {
            if (isNonVideoId(p.id)) continue;
            const std::string bk = canonicalBucket(p.id, std::string());
            Agg &a = byKey[bk];
            if (a.repId.empty()) a.repId = p.id;
            a.rawIds.insert(p.id);
            a.touchedEps.emplace(p.s, p.e);
            if (p.s > 0 || p.e > 0) a.isSeriesHint = true;
            a.maxProgress = std::max(a.maxProgress, p.progress);
            const long long stamp = p.updatedMs > 0
                ? p.updatedMs
                : progressStamps.get(umpgw::progressKey(p.id, p.s, p.e, p.dub, p.profile));
            if (stamp > a.latestMs) { a.latestMs = stamp; a.repId = p.id; }
            if (umpgw::ProgressFinished::watchedAt(p.positionMs, p.durationMs))
                a.finishedEps.emplace(p.s, p.e);
        }

        // 2. ProgressFinished (catches movies watched to the end even if later reopened at 5%).
        const json finArr = progressFinished.list(prof);
        if (finArr.is_array()) {
            for (const auto &f : finArr) {
                if (!f.is_object()) continue;
                const std::string id = f.value("id", std::string());
                if (isNonVideoId(id)) continue;
                const std::string bk = canonicalBucket(id, std::string());
                Agg &a = byKey[bk];
                if (a.repId.empty()) a.repId = id;
                a.rawIds.insert(id);
                const int s = f.value("s", 0), e = f.value("e", 0);
                a.touchedEps.emplace(s, e);
                a.finishedEps.emplace(s, e);
                if (s > 0 || e > 0) a.isSeriesHint = true;
                const long long fm = f.value("finishedMs", 0LL);
                if (fm > a.latestMs) a.latestMs = fm;
            }
        }

        // 3. WatchSessions (true watch duration + title/imdb/year metadata for off-catalog searches).
        const json sessArr = watchSessions.list(0, std::numeric_limits<long long>::max(), prof);
        if (sessArr.is_array()) {
            for (const auto &r : sessArr) {
                if (!r.is_object()) continue;
                const std::string id = r.value("id", std::string());
                if (isNonVideoId(id)) continue;
                const std::string himdb = r.value("imdbId", std::string());
                const std::string bk = canonicalBucket(id, himdb);
                Agg &a = byKey[bk];
                if (a.repId.empty()) a.repId = id;
                a.rawIds.insert(id);
                a.watchedMs += std::max(0LL, r.value("watchedMs", 0LL));
                const int s = r.value("s", 0), e = r.value("e", 0);
                a.touchedEps.emplace(s, e);
                if (r.value("watched", false)) a.finishedEps.emplace(s, e);
                if (s > 0 || e > 0 || r.value("type", std::string()) == "series") a.isSeriesHint = true;
                const long long endMs = r.value("endMs", 0LL);
                if (endMs > a.latestMs) a.latestMs = endMs;
                if (a.hintTitle.empty()) a.hintTitle = r.value("title", std::string());
                if (a.hintImdb.empty() && umpgw::isTconst(himdb)) a.hintImdb = himdb;
                if (a.hintYear <= 0) a.hintYear = r.value("year", 0);
                if (a.hintType.empty()) a.hintType = r.value("type", std::string());
            }
        }

        // 4. Resolve each aggregated history title and compute its engagement signal.
        for (const auto &[bk, a] : byKey) {
            (void)bk;
            umpgw::RecItem item = resolveHistoryItem(a.repId, titles, pool, meta,
                                                     a.hintTitle, a.hintImdb, a.hintYear,
                                                     a.hintType.empty() ? (a.isSeriesHint ? "series" : "") : a.hintType);
            for (const auto &rid : a.rawIds) {
                st.excludeIds.insert(rid);
                if (const std::string ck = umpgw::recCatIdKey(rid); !ck.empty()) st.excludeCatKeys.insert(ck);
            }
            if (!item.id.empty()) st.excludeIds.insert(item.id);
            if (!item.tconst.empty()) {
                st.excludeTconsts.insert(item.tconst);
                st.excludeIds.insert("imdb_" + item.tconst);
            }
            if (!item.catKey.empty()) st.excludeCatKeys.insert(item.catKey);

            const bool isSeries = (item.type == "series") || a.isSeriesHint;
            if (item.type.empty()) item.type = isSeries ? "series" : "movie";
            const auto v = umpgw::scoreHistoryEngagement(
                isSeries, static_cast<int>(a.touchedEps.size()), static_cast<int>(a.finishedEps.size()),
                a.maxProgress, a.watchedMs, a.latestMs, now);
            if (std::abs(v.weight) > 1e-6 || v.canSeedBecause) {
                st.signals.push_back(umpgw::ViewerSignal{
                    std::move(item), v.weight, a.latestMs, v.canSeedBecause, v.strongSeed, false, false
                });
            }
        }

        // 5. Watchlist (+0.55 explicit interest signal; NOT excluded from discovery) & Dismissed (-0.85 + hard exclude).
        const std::string libProf = libraryProfileOf(prof);
        for (const auto &wid : viewerLibrary.watchlistIds(libProf)) {
            if (isNonVideoId(wid)) continue;
            umpgw::RecItem item = resolveHistoryItem(wid, titles, pool, meta, "", "", 0, "");
            if (!item.genres.empty() || item.tmdbId > 0)
                st.signals.push_back(umpgw::ViewerSignal{std::move(item), 0.55, 0, false, false, true, false});
        }
        for (const auto &did : viewerLibrary.dismissed(libProf)) {
            if (isNonVideoId(did)) continue;
            umpgw::RecItem item = resolveHistoryItem(did, titles, pool, meta, "", "", 0, "");
            st.excludeIds.insert(did);
            if (!item.tconst.empty()) {
                st.excludeTconsts.insert(item.tconst);
                st.excludeIds.insert("imdb_" + item.tconst);
            }
            if (!item.catKey.empty()) st.excludeCatKeys.insert(item.catKey);
            if (!item.genres.empty() || item.tmdbId > 0)
                st.signals.push_back(umpgw::ViewerSignal{std::move(item), -0.85, 0, false, false, false, true});
        }

        return st;
    };

    // Unified viewer feed builder shared by /api/catalog, /api/rows, and /api/recommendations so all
    // endpoints agree on shelf dedup and every injected series_index card exists in /api/catalog's titles.
    struct BuiltViewerFeed {
        umpgw::ViewerFeedResult feed;
        json extraTitles = json::object();
    };
    auto buildFeedForViewer = [&](const json &titles, const json &staticRows,
                                  const std::string &prof, uint64_t seed,
                                  int maxAge, bool composeHome) -> BuiltViewerFeed {
        BuiltViewerFeed out;
        const auto pool = getSeriesPool();
        const auto metaSnap = recMeta.snapshot();
        const CollectedViewerState st = collectViewerState(prof, titles, *pool, metaSnap.get());

        // Filter series_index pool by parental age cap when one is active.
        std::vector<umpgw::RecItem> eligiblePool;
        if (maxAge >= std::numeric_limits<int>::max()) {
            eligiblePool = pool->items;
        } else {
            eligiblePool.reserve(pool->items.size());
            for (const auto &it : pool->items) {
                const int age = !it.tconst.empty() ? ageRatings.ageOfTc(it.tconst) : -1;
                if (age >= 0 && age <= maxAge) eligiblePool.push_back(it);
            }
        }

        out.feed = umpgw::composeViewerFeed(
            titles, staticRows, eligiblePool, metaSnap.get(),
            st.signals, st.excludeIds, st.excludeTconsts, st.excludeCatKeys,
            seed, composeHome);

        // Project ONLY the ~20-50 series_index cards that landed on a shelf into extraTitles.
        for (const auto &sid : out.feed.injectedSeriesIds) {
            if (titles.is_object() && titles.contains(sid)) continue;
            auto it = pool->byId.find(sid);
            if (it == pool->byId.end()) continue;
            const umpgw::RecItem &ri = pool->items[it->second];
            const int age = !ri.tconst.empty() ? ageRatings.ageOfTc(ri.tconst) : -1;
            out.extraTitles[sid] = umpgw::recSeriesCardJson(ri, age);
        }
        return out;
    };

    // Priority TMDB enrichment source for RecMetaStore:
    //   1) Watched history & watchlist tconsts (so the viewer's own seeds get TMDB graph edges first!)
    //   2) Playable video catalog titles
    //   3) Top 250 highest-rated playable series_index titles
    recMeta.setSource([&] {
        std::vector<umpgw::RecMetaStore::Want> out;
        std::unordered_set<std::string> seen;
        auto push = [&](const std::string &tc, bool tv) {
            if (umpgw::isTconst(tc) && seen.insert(tc).second) out.push_back({tc, tv});
        };
        const auto sp = getSnap();
        const json noObj = json::object();
        const json &titles = (sp && sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object())
                           ? sp->parsed["titles"] : noObj;
        const auto pool = getSeriesPool();

        std::unordered_set<std::string> seenRawIds;
        for (const auto &p : progress.recent(-1, std::string())) {
            if (p.id.rfind("ytv_", 0) == 0 || p.id.rfind("ytm_", 0) == 0) continue;
            if (!seenRawIds.insert(p.id).second) continue;
            const bool tv = (p.s > 0 || p.e > 0);
            const umpgw::RecItem ri = resolveHistoryItem(p.id, titles, *pool, nullptr, "", "", 0, tv ? "series" : "");
            if (umpgw::isTconst(ri.tconst)) push(ri.tconst, ri.type == "series" || tv);
        }
        const json allSess = watchSessions.list(0, std::numeric_limits<long long>::max(), std::string());
        if (allSess.is_array()) {
            for (const auto &r : allSess) {
                if (!r.is_object()) continue;
                const std::string id = r.value("id", std::string());
                if (id.rfind("ytv_", 0) == 0 || id.rfind("ytm_", 0) == 0) continue;
                const umpgw::RecItem ri = resolveHistoryItem(id, titles, *pool, nullptr,
                    r.value("title", std::string()), r.value("imdbId", std::string()),
                    r.value("year", 0), r.value("type", std::string()));
                if (umpgw::isTconst(ri.tconst)) push(ri.tconst, ri.type == "series");
            }
        }
        for (const auto &wid : viewerLibrary.watchlistIds(std::string())) {
            const umpgw::RecItem ri = resolveHistoryItem(wid, titles, *pool, nullptr, "", "", 0, "");
            if (umpgw::isTconst(ri.tconst)) push(ri.tconst, ri.type == "series");
        }

        for (const auto &[id, t] : titles.items()) {
            if (!t.is_object() || !t.value("available", false)) continue;
            if (umpgw::isAudioSource(t.value("source", std::string()))) continue;
            const bool tv = t.value("type", std::string()) == "series";
            std::string tc = t.value("imdbId", std::string());
            if (!umpgw::isTconst(tc) && id.rfind("imdb_tt", 0) == 0) tc = id.substr(5);
            if (!umpgw::isTconst(tc) && tv) tc = tconstForCatalogTitle(tconstResolver, id, t, sp->idToRef);
            if (umpgw::isTconst(tc)) push(tc, tv);
        }

        size_t addedPool = 0;
        for (const auto &ri : pool->items) {
            if (addedPool >= 250) break;
            if (!umpgw::isTconst(ri.tconst)) continue;
            if (seen.insert(ri.tconst).second) { out.push_back({ri.tconst, true}); ++addedPool; }
        }
        return out;
    });
    if (umediaCatalogMode) recMeta.start();

    // ---- umedia film matcher (server/UmediaMatch.h) ---------------------------------------------------
    // The build asks umedia's live search about UMP_IMDB_RESOLVE chart films (10) and no more — every other
    // one was «нет источника» whether umedia had it or not («Игра в имитацию», 2026-10-23: the TV said so
    // while the owner watched it on umedia through ForkPlayer). This walks the published catalog's
    // unresolved films, one search every UMP_MOVIE_MATCH_PACE_MS (4 s; the whole catalog is ~185 of them,
    // so ~15 minutes once, then only what is new), remembers every answer (umedia_movie_map.json: a hit
    // applies at every build with no request, a miss waits a fortnight), and splices what it found into
    // the CURRENT snapshot — not a rebuild, no crawl. Three failed searches in a row end the pass (umedia's
    // search.php goes quiet for stretches); the next one comes with the next publish or in half an hour.
    // UMP_MOVIE_MATCH=0 switches it off; =1 runs it even when the build itself stays off umedia (tests).
    // 1 = re-published, 0 = nothing to splice, -1 = busy (a build is running; it applies the memo itself).
    auto applyFilmMemo = [&]() -> int {
        bool expected = false;
        if (!rebuilding.compare_exchange_strong(expected, true)) return -1;
        int published = 0;
        try {
            const auto cur = getSnap();
            if (cur->parsed.is_object() && cur->parsed.contains("titles") && cur->parsed["titles"].is_object()) {
                json doc = cur->parsed;
                std::map<std::string, std::string> refs = cur->idToRef;
                int n = 0;
                for (auto &[id, t] : doc["titles"].items()) {
                    if (!t.is_object() || id.rfind("imdb_", 0) != 0 || t.value("type", std::string()) != "movie") continue;
                    const auto av = t.find("available");
                    if (av == t.end() || !av->is_boolean() || av->get<bool>()) continue;
                    const auto h = movieMemo.hit(t.value("imdbId", std::string()));
                    if (!h) continue;
                    refs[id] = h->ref;
                    t["source"] = "umedia";
                    t["dub"] = "umedia";
                    t["available"] = true;
                    t["seasons"] = h->browsable ? 1 : 0;
                    if (!h->poster.empty()) t["poster"] = proxiedPoster(h->poster);
                    ++n;
                }
                if (n > 0) {
                    auto s = std::make_shared<CatalogSnapshot>();
                    s->json = doc.dump();
                    s->builtAtMs = cur->builtAtMs;     // not a rebuild: the crawl is as old as it was
                    s->projection = cur->projection;
                    s->ytmusicAtMs = cur->ytmusicAtMs;
                    s->idToRef = std::move(refs);
                    s->offers = cur->offers;
                    hydrateSnap(s);
                    bool swapped = false;
                    {   // compare-and-swap: never replace a snapshot published after `cur` was taken
                        std::lock_guard<std::mutex> lk(snapMutex);
                        if (snap == cur) { snap = s; swapped = true; }
                    }
                    if (swapped) {
                        writeSnapCache(s);
                        published = 1;
                        std::cout << "Umedia film matcher: " << n << " film(s) play from umedia now - catalog re-published" << std::endl;
                    }
                }
            }
        } catch (const std::exception &ex) {
            std::cerr << "warning: umedia film splice failed: " << ex.what() << std::endl;
        } catch (...) {}
        rebuilding.store(false);
        return published;
    };
    // One film against umedia's live search: its Russian title, then the original. A hit or a clean miss
    // goes into the memo; a failed search (network, rate limit) leaves nothing behind — asked again later.
    enum class FilmLook { Hit, Miss, Failed };
    auto lookUpFilm = [&](const FilmAsk &a) -> std::pair<FilmLook, std::optional<umpgw::UmediaMovieMemo::Hit>> {
        const std::string qs[2] = { a.title, a.orig };
        bool answered = false;
        for (int i = 0; i < 2; ++i) {
            if (qs[i].empty() || (i == 1 && umpgw::umediaMatchKey(a.orig) == umpgw::umediaMatchKey(a.title))) continue;
            auto res = umedia->search(qs[i], {});
            if (!res) continue;
            answered = true;
            const int pick = umpgw::pickUmediaMovie(*res, {a.title, a.orig, a.year});
            if (pick < 0) continue;
            const ump::SearchResult &r = (*res)[static_cast<size_t>(pick)];
            umpgw::UmediaMovieMemo::Hit h{ r.sourceRef, r.rawTitle, r.posterUrl.value_or(std::string()),
                                           r.year.value_or(0), r.isBrowsable };
            movieMemo.putHit(a.tconst, h);
            return { FilmLook::Hit, h };
        }
        if (!answered) return { FilmLook::Failed, std::nullopt };
        movieMemo.putMiss(a.tconst);
        return { FilmLook::Miss, std::nullopt };
    };
    const bool filmMatchOn = umediaCatalogMode && [] {
        const char *e = std::getenv("UMP_MOVIE_MATCH");
        if (e && std::string(e) == "0") return false;
        if (e && std::string(e) == "1") return true;
        const char *u = std::getenv("UMP_UMEDIA_SOURCE");
        return !(u && std::string(u) == "0");
    }();
    std::thread filmMatchThread;
    if (filmMatchOn) {
        filmMatchThread = std::thread([&] {
            int paceMs = 4000;
            if (const char *p = std::getenv("UMP_MOVIE_MATCH_PACE_MS")) { try { paceMs = std::max(0, std::stoi(p)); } catch (...) {} }
            constexpr long long kMissTtlMs = 14LL * 24 * 3600 * 1000;
            auto takeAsks = [&] {
                std::lock_guard<std::mutex> lk(filmMatchMu);
                std::vector<FilmAsk> v(filmMatchAsks.begin(), filmMatchAsks.end());
                filmMatchAsks.clear();
                return v;
            };
            // Films a viewer asked about: looked at now, then spliced in at once. (An ask for a film the memo
            // already has — /api/title/resolve found it — is just "splice it".)
            auto serveAsks = [&] {
                bool found = false;
                for (const FilmAsk &a : takeAsks()) {
                    if (movieMemo.hit(a.tconst)) { found = true; continue; }
                    if (a.title.empty() && a.orig.empty()) continue;
                    if (lookUpFilm(a).first == FilmLook::Hit) found = true;
                }
                if (found) { std::lock_guard<std::mutex> lk(filmMatchMu); filmMatchSplice = true; }
                return found;
            };
            auto trySplice = [&] {
                bool want;
                { std::lock_guard<std::mutex> lk(filmMatchMu); want = filmMatchSplice; }
                if (want && applyFilmMemo() >= 0) { std::lock_guard<std::mutex> lk(filmMatchMu); filmMatchSplice = false; }
            };
            for (;;) {
                bool pass = false;
                {
                    std::unique_lock<std::mutex> lk(filmMatchMu);
                    const bool woke = filmMatchCv.wait_for(lk, filmMatchSplice ? std::chrono::seconds(20) : std::chrono::seconds(1800),
                        [&] { return filmMatchStop || filmMatchWoken || !filmMatchAsks.empty(); });
                    if (filmMatchStop) return;
                    pass = filmMatchWoken || (!woke && !filmMatchSplice);
                    filmMatchWoken = false;
                }
                serveAsks();
                trySplice();
                if (!pass) continue;
                // The pass: every film the published catalog cannot play and the memo knows nothing fresh about.
                std::vector<FilmAsk> todo;
                {
                    const auto sp = getSnap();
                    if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object())
                        for (const auto &[id, t] : sp->parsed["titles"].items()) {
                            if (!t.is_object() || id.rfind("imdb_", 0) != 0 || t.value("type", std::string()) != "movie") continue;
                            const auto av = t.find("available");
                            if (av == t.end() || !av->is_boolean() || av->get<bool>()) continue;
                            const std::string tc = t.value("imdbId", std::string());
                            if (!umpgw::wantedIsTconst(tc) || movieMemo.hit(tc) || movieMemo.recentMiss(tc, kMissTtlMs)) continue;
                            todo.push_back(FilmAsk{ tc, t.value("title", std::string()), t.value("origTitle", std::string()), t.value("year", 0) });
                        }
                }
                if (todo.empty()) continue;
                int found = 0, missed = 0, failedRun = 0;
                bool cut = false;
                for (const FilmAsk &a : todo) {
                    {
                        std::unique_lock<std::mutex> lk(filmMatchMu);
                        filmMatchCv.wait_for(lk, std::chrono::milliseconds(paceMs), [&] { return filmMatchStop || !filmMatchAsks.empty(); });
                        if (filmMatchStop) return;
                    }
                    if (serveAsks()) trySplice();
                    if (movieMemo.hit(a.tconst)) continue;   // an ask got there first
                    const FilmLook r = lookUpFilm(a).first;
                    if (r == FilmLook::Failed) {
                        if (++failedRun >= 3) { cut = true; break; }
                        continue;
                    }
                    failedRun = 0;
                    if (r == FilmLook::Hit) {
                        ++found;
                        { std::lock_guard<std::mutex> lk(filmMatchMu); filmMatchSplice = true; }
                        if (found % 10 == 0) trySplice();   // a big first pass shows up as it goes
                    } else {
                        ++missed;
                    }
                }
                trySplice();
                std::cout << "Umedia film matcher: " << todo.size() << " film(s) looked up - " << found << " on umedia, "
                          << missed << " not" << (cut ? "; umedia search stopped answering - the rest next time" : "")
                          << " (" << movieMemo.hitCount() << " known in all)" << std::endl;
            }
        });
    }

    // ---- YouTube Music shelf refresh (server/YtMusicShelf.h) ------------------------------------------
    // The «YouTube Music» shelf — and with it the TV's «Музыка» tab — comes only from buildUmediaCatalog,
    // which the week-long cache window above runs about weekly: the shelf showed a home feed up to a week
    // old, and an InnerTube failure during that one build left it empty for the week. This refetches just
    // the YouTube Music home feed (InnerTube only, never a umedia call) every UMP_YTMUSIC_REFRESH_H hours
    // (24; 0 = off), and every UMP_YTMUSIC_RETRY_MIN minutes (30) instead while the published catalog has
    // the source on but no titles from it, or after a refresh that brought nothing back. The fresh shelf
    // is spliced into the CURRENT snapshot: the previous ytm_* titles, trees and row are replaced and
    // everything else is kept, builtAtMs and the projection stamp included — this is not a rebuild, the
    // crawl is exactly as old as it was. Published under the same rebuilding guard + compare-and-swap as
    // reoverlaySnap; the network fetch runs BEFORE the guard is taken, so a manual rebuild is never turned
    // away for the length of a fetch. A refresh that fails keeps the published shelf.
    // 1 = re-published, 0 = nothing to splice into (yet), -1 = busy (a build is running: its publish brings
    // a fresh shelf and wakes the thread), -2 = the feed brought nothing usable.
    auto refreshYtmShelf = [&]() -> int {
        auto setOutcome = [&](const std::string &o) {
            std::lock_guard<std::mutex> lk(obsMutex); ytmRefreshOutcome = o; ytmRefreshAtMs = nowMs();
        };
        {
            const auto cur = getSnap();
            if (!cur->parsed.is_object() || !cur->parsed.contains("titles") || !cur->parsed["titles"].is_object()
                || cur->parsed["titles"].empty()) { setOutcome("skipped: no catalog published yet"); return 0; }
        }
        if (rebuilding.load()) { setOutcome("skipped: a catalog build is running"); return -1; }
        std::string err;
        const umpgw::YtmShelf fresh = fetchYtMusicShelf(*ytmusic, err);
        if (g_shuttingDown) return 0;
        if (fresh.order.empty()) {
            setOutcome("failed: " + err);
            std::cout << "YouTube Music shelf: refresh failed (" << err << ") - keeping the published shelf" << std::endl;
            return -2;
        }
        bool expected = false;
        if (!rebuilding.compare_exchange_strong(expected, true)) { setOutcome("skipped: a catalog build is running"); return -1; }
        int result = -2;
        std::string summary;
        try {
            const auto cur = getSnap();
            const umpgw::YtmSplice sp = umpgw::spliceYtMusicShelf(cur->parsed, fresh);
            if (!sp.ok()) {
                err = "none of the " + std::to_string(fresh.order.size()) + " cards it listed came with tracks";
            } else {
                auto s = std::make_shared<CatalogSnapshot>();
                s->json = sp.catalog.dump();
                s->builtAtMs = cur->builtAtMs;     // still the crawl's age: this is not a rebuild
                s->projection = cur->projection;   // …nor a new projection: a stale one must stay stale
                s->ytmusicAtMs = nowMs();
                s->idToRef = cur->idToRef;
                s->offers = cur->offers;
                hydrateSnap(s);
                bool swapped = false;
                {   // compare-and-swap: never replace a snapshot published after `cur` was taken
                    std::lock_guard<std::mutex> lk(snapMutex);
                    if (snap == cur) { snap = s; swapped = true; }
                }
                if (swapped) {
                    writeSnapCache(s);
                    result = 1;
                    summary = std::to_string(sp.cards) + " cards (" + std::to_string(sp.added) + " new, "
                            + std::to_string(sp.removed) + " gone";
                    if (sp.kept) summary += ", " + std::to_string(sp.kept) + " kept their published tracks";
                    if (sp.dropped) summary += ", " + std::to_string(sp.dropped) + " left out without tracks";
                    summary += ")";
                    if (const auto mr = sp.catalog.find("musicRows"); mr != sp.catalog.end() && mr->is_array())
                        summary += ", the account's «Музыка» tab: " + std::to_string(mr->size()) + " shelves";
                } else {
                    result = -1;
                }
            }
        } catch (const std::exception &ex) {
            err = ex.what();
        } catch (...) {
            err = "unknown error";
        }
        rebuilding.store(false);
        if (result == 1) {
            setOutcome("ok: " + summary);
            std::cout << "YouTube Music shelf refreshed: " << summary << "; catalog re-published" << std::endl;
        } else if (result == -1) {
            setOutcome("skipped: the catalog changed meanwhile");
        } else {
            setOutcome("failed: " + err);
            std::cout << "YouTube Music shelf: refresh failed (" << err << ") - keeping the published shelf" << std::endl;
        }
        return result;
    };
    const double ytmRefreshH = [] {   // capped at a year, so the millisecond arithmetic below cannot overflow
        const char *e = std::getenv("UMP_YTMUSIC_REFRESH_H");
        return std::min(e ? std::atof(e) : 24.0, 8760.0);
    }();
    const double ytmRetryMin = [] {
        const char *e = std::getenv("UMP_YTMUSIC_RETRY_MIN");
        const double v = e ? std::atof(e) : 30.0;
        return v > 0 ? std::min(v, 10080.0) : 30.0;
    }();
    std::thread ytmRefreshThread;
    if (umediaCatalogMode && ytmusic->enabled() && ytmRefreshH > 0) {
        const long long everyMs = static_cast<long long>(ytmRefreshH * 3600.0 * 1000.0);
        const long long retryMs = static_cast<long long>(ytmRetryMin * 60.0 * 1000.0);
        std::cout << "YouTube Music shelf: refreshed every " << ytmRefreshH << " h (retry after "
                  << ytmRetryMin << " min)" << std::endl;
        ytmRefreshThread = std::thread([&, everyMs, retryMs] {
            // Never in the first minutes after a start: a short-lived instance (the integration tests, a
            // verification run) must not see its catalog change under it, and a stale cache is being
            // rebuilt then anyway.
            long long notBefore = nowMs() + std::min(retryMs, 120000LL);
            for (;;) {
                long long due = notBefore;
                {   // the snapshot is released before the (up to a day long) wait
                    const auto sp = getSnap();
                    const auto cnt = sp->sourceCounts.find("ytmusic");
                    // A shelf whose rows predate the per-track artist and length is due as soon as allowed, and
                    // so is one that does not match the account (signed in without its shelves, or the reverse).
                    if (cnt != sp->sourceCounts.end() && cnt->second > 0)
                        due = (ytmRowsPredateTrackInfo(sp->parsed) || ytmAccountShelvesStale(sp->parsed, ytmusic->signedIn()))
                            ? notBefore : std::max(sp->ytmusicAtMs + everyMs, notBefore);
                }
                { std::lock_guard<std::mutex> lk(obsMutex); ytmRefreshNextMs = due; }
                {
                    std::unique_lock<std::mutex> lk(ytmRefreshMu);
                    const long long waitMs = due - nowMs();
                    if (waitMs > 0)
                        ytmRefreshCv.wait_for(lk, std::chrono::milliseconds(waitMs), [&] { return ytmRefreshStop || ytmRefreshWoken; });
                    if (ytmRefreshStop) return;
                    if (ytmRefreshWoken) { ytmRefreshWoken = false; continue; }   // a new snapshot: when is ITS shelf due?
                }
                if (nowMs() < due) continue;   // woke a little early
                const int r = refreshYtmShelf();
                notBefore = nowMs() + (r == -1 ? std::min(retryMs, 300000LL) : retryMs);
            }
        });
    }

    // On-disk cache for proxied poster images (kept on this PC; served to the client over the LAN,
    // so covers load from the gateway cache instead of hitting umedia every time).
    std::string imgCacheDir;
    {
        std::filesystem::path base = gwCacheRoot() / "imgcache";
        std::error_code ec;
        std::filesystem::create_directories(base, ec);
        imgCacheDir = base.string();
    }

    // Offline downloads: a cache dir on this PC, served at /dl over the LAN. Survives internet outages.
    std::string downloadsDir;
    {
        std::filesystem::path base = gwCacheRoot() / "downloads";
        std::error_code ec;
        std::filesystem::create_directories(base, ec);
        downloadsDir = base.string();
    }
    ump::DownloadManager downloads(downloadsDir);

    // ---- prepared copies: the PC re-encodes an episode once so the TV can decode it in HARDWARE ----
    // See server/Prepare.h for why this exists (B-frame XviD rips force the television into software
    // decoding, which never reaches its video plane). The encoder is a Python child process — PyAV is
    // already a dependency of the tools in this repo, and no ffmpeg binary exists on this machine.
    std::string preparedDir;
    {
        std::filesystem::path base = gwCacheRoot() / "prepared";
        std::error_code ec;
        std::filesystem::create_directories(base, ec);
        preparedDir = base.string();
    }
    auto prepEnvInt = [](const char *k, int d) {
        if (const char *v = std::getenv(k)) { try { return std::stoi(v); } catch (...) {} }
        return d;
    };
    const long long preparedBudget = static_cast<long long>(prepEnvInt("UMP_PREPARED_GB", 40)) * 1024LL * 1024LL * 1024LL;
    // Refuse to start an encode that would leave the volume under this much free space. A prepared copy
    // is a cache; filling the disk the user keeps everything else on is never an acceptable trade.
    const long long preparedFloor = static_cast<long long>(prepEnvInt("UMP_PREPARED_FLOOR_GB", 20)) * 1024LL * 1024LL * 1024LL;
    // How long the encoder may print nothing before it is treated as wedged. A healthy run prints a
    // progress line every few hundred ms of wall clock (one per 5 s of content), so this only fires on a
    // source that stopped answering — the provider throttling this gateway's IP is a documented event.
    const int prepareStallSec = prepEnvInt("UMP_PREPARE_STALL_SEC", 300);
    // How many episodes ahead the look-ahead reaches. One was not enough: an encode that fails, or a
    // season that ends, left the user watching the raw rip — six decoder freezes per episode, measured.
    const int prepareAhead = std::max(1, prepEnvInt("UMP_PREPARE_AHEAD", 2));
    // How many "continue watching" cards are kept converted in the background. See the sweeper below.
    const int prepareContinue = std::max(0, prepEnvInt("UMP_PREPARE_CONTINUE", 2));
    // UMP_PREPARE=0 / UMP_CREDITS=0 switch the converter / the credits analyser off outright (the
    // startup line then says OFF, the continue-row sweeper never starts, /api/streams queues nothing).
    // For a second gateway on a COPY of the user's data — a verification or test instance — which
    // must not start encoding or analysing episodes of the user's real watch history.
    auto envOff = [](const char *k) { const char *v = std::getenv(k); return v && std::string(v) == "0"; };
    const std::string prepareScript = [&envOff] {
        if (envOff("UMP_PREPARE")) return std::string();
        if (const char *p = std::getenv("UMP_PREPARE_SCRIPT"); p && *p) return std::string(p);
        for (const char *c : { "tools/prepare_episode.py", "../tools/prepare_episode.py",
                               "../../tools/prepare_episode.py" }) {
            std::error_code ec;
            if (std::filesystem::exists(c, ec)) return std::filesystem::absolute(c, ec).string();
        }
        return std::string();
    }();
    // The encoder's interpreter (pyavProbe, started at the top of main()).
    std::string pythonPath;
    const std::string pythonExe = [&pythonPath, &pyavProbe] {
        ProbeResult r = pyavProbe.get();
        for (const auto &l : r.log) std::cout << l << std::endl;
        pythonPath = r.path;
        return r.exe;
    }();

    // The YouTube Music resolver's interpreter (ytdlpProbe, started at the top of main()).
    if (ytdlpProbe.valid()) ytdlpCfg->pythonExe = ytdlpProbe.get().exe;
    if (ytHomeOn) ytdlpHomeCfg->pythonExe = ytdlpCfg->pythonExe;
    if (ytmOn && ytdlpCfg->ytdlpExe.empty()) {
        if (!ytdlpCfg->pythonExe.empty()) {
            std::cout << "YouTube Music: streams resolved via \"" << ytdlpCfg->pythonExe << "\" -m yt_dlp" << std::endl;
            umpgw::ytDlpWorkerPrestart(ytdlpCfg->pythonExe);   // a warm yt-dlp (server/YtDlpWorker.h): even the first track skips the python start
        }
        if (ytdlpCfg->pythonExe.empty())
            std::cout << "YouTube Music: no yt-dlp found (set UMP_YTDLP or `pip install yt-dlp`) — "
                         "metadata works, playback will fail until one is available" << std::endl;
    }

    memMark("interpreter probes");
    ump::PrepareManager prepared(
        preparedDir,
        [&prepareScript, &pythonExe, &pythonPath, prepareStallSec](const std::string &url, const std::string &ua, const std::string &referer,
                                     const std::string &out, const std::function<void(double)> &onProgress) {
            if (prepareScript.empty() || pythonExe.empty()) {
                std::cerr << "prepare: no converter (need tools/prepare_episode.py and a Python with PyAV)"
                          << std::endl;
                return false;
            }
            std::vector<std::string> args{prepareScript, "--url", url, "--out", out};
            if (!ua.empty())      { args.emplace_back("--ua"); args.emplace_back(ua); }
            if (!referer.empty()) { args.emplace_back("--referer"); args.emplace_back(referer); }
            std::string lastErr;
            std::vector<std::string> env;
            if (!pythonPath.empty()) env.push_back("PYTHONPATH=" + pythonPath);
            const int rc = ump::runProcess(pythonExe, args, [&](const std::string &line) {
                if (line.rfind("progress ", 0) == 0) {
                    try { onProgress(std::stod(line.substr(9))); } catch (...) {}
                } else {
                    lastErr = line;
                    std::cout << "prepare: " << line << std::endl;
                }
            }, /*lowPriority=*/true, env, /*stallMs=*/1000LL * prepareStallSec);
            if (rc == ump::kStalledExitCode)
                std::cerr << "prepare: converter went silent for " << prepareStallSec
                          << "s and was killed (source stalled?)" << std::endl;
            else if (rc != 0)
                std::cerr << "prepare: converter exited " << rc << " (" << lastErr << ")" << std::endl;
            return rc == 0;
        },
        preparedBudget);
    // One line at startup so a machine with no Python/PyAV says so once, instead of failing per episode.
    std::cout << "Prepared copies: " << preparedDir << " (budget " << (preparedBudget / (1024LL * 1024LL * 1024LL))
              << " GB, free " << (prepared.freeBytes() / (1024LL * 1024LL * 1024LL)) << " GB"
              << (envOff("UMP_PREPARE") ? std::string(", CONVERTER OFF (UMP_PREPARE=0)")
                  : prepareScript.empty() || pythonExe.empty()
                      ? std::string(", CONVERTER OFF — needs a Python with PyAV (pip install av)")
                      : ", via " + pythonExe)
              << ")" << std::endl;

    // ---- raw look-ahead cache (/cache): the ORIGINAL files, for the ExoPlayer client ----------------
    // The PC as an optional cache "for more stable loading" instead of a transcoding crutch (see
    // server/CachePolicy.h). Same DownloadManager as the user's /dl downloads, its own directory and
    // contract: a byte budget with eviction, one transfer at a time, and a rate cap — the look-ahead
    // fetches the NEXT episode from the very CDN the television is streaming the current one from, over
    // the same uplink, and must never be the reason that stream stutters.
    //   UMP_CACHE=0            off (a verification instance on a COPY of the user's data)
    //   UMP_CACHE_GB           budget, default 40 (the prepared copies' default)
    //   UMP_CACHE_RATE_KBPS    per-transfer cap in KiB/s, default 2048 (≈16 Mbit/s: a 350 MB .avi in
    //                          ~3 min, a 1.5 GB 1080p .mkv in ~13 — well inside one 40-minute episode); 0 = none
    //   UMP_CACHE_MAX_ACTIVE   parallel transfers, default 1
    // The free-space floor is the prepared copies' (UMP_PREPARED_FLOOR_GB): same volume, same rule.
    // Directory "rawcache", not "cache": the startup cleanup below deletes whatever its manifest does
    // not know, so the name must never be one another program could plausibly share.
    std::string rawCacheDir;
    {
        std::filesystem::path base = gwCacheRoot() / "rawcache";
        std::error_code ec;
        std::filesystem::create_directories(base, ec);
        rawCacheDir = base.string();
    }
    const bool rawCacheOn = !envOff("UMP_CACHE");
    ump::DownloadManager rawCache(rawCacheDir);
    rawCache.setMaxActive(std::max(1, prepEnvInt("UMP_CACHE_MAX_ACTIVE", 1)));
    rawCache.setRateLimit(static_cast<long long>(std::max(0, prepEnvInt("UMP_CACHE_RATE_KBPS", 2048))) * 1024LL);
    rawCache.setBudget(static_cast<long long>(std::max(0, prepEnvInt("UMP_CACHE_GB", 40))) * 1024LL * 1024LL * 1024LL);
    {
        // Startup housekeeping, this directory only (nothing but cache copies ever lives here): forget
        // entries whose file is gone, sweep strays a crash left, and get back under the budget.
        const json rc = rawCache.reconcile(/*dryRun=*/false);
        const json pr = rawCache.prune(std::string(), /*dryRun=*/false);
        if (rc.value("removedEntries", 0) > 0 || !rc["orphanFiles"].empty() || !pr["evicted"].empty())
            std::cout << "cache: startup cleanup dropped " << rc.value("removedEntries", 0) << " dead entries, "
                      << rc["orphanFiles"].size() << " stray files, evicted " << pr["evicted"].size() << std::endl;
    }
    // Which engine each client device plays with — the latest LAN device's (the television's) decides
    // what the «Продолжить» sweeper prepares (CachePolicy.h, EngineTracker).
    umpgw::EngineTracker lastEngine((gwStateRoot() / "cache_engine.json").string());
    std::cout << "Raw cache: " << rawCacheDir << " (budget " << (rawCache.budget() / (1024LL * 1024LL * 1024LL))
              << " GB, " << (rawCache.bytesOnDisk() / (1024LL * 1024LL)) << " MB used, rate cap "
              << (rawCache.rateLimit() > 0 ? std::to_string(rawCache.rateLimit() / 1024) + " KiB/s" : std::string("none"))
              << (rawCacheOn ? std::string() : std::string(", LOOK-AHEAD OFF (UMP_CACHE=0)"))
              << ", prefetch follows " << (lastEngine.known() ? umpgw::engineName(lastEngine.last()) : "unknown")
              << (lastEngine.known() && !lastEngine.lastDevice().empty() ? " of " + lastEngine.lastDevice() : std::string())
              << ")" << std::endl;

    // ---- where the credits begin (server/Credits.h + tools/detect_credits.py) ----------------------
    // The television shows its next-episode card the moment the picture cuts to the credits, and this
    // is where that moment is found: one look at the tail of the file, remembered per episode.
    const std::string creditsScript = [&envOff] {
        if (envOff("UMP_CREDITS")) return std::string();
        if (const char *p = std::getenv("UMP_CREDITS_SCRIPT"); p && *p) return std::string(p);
        for (const char *c : { "tools/detect_credits.py", "../tools/detect_credits.py",
                               "../../tools/detect_credits.py" }) {
            std::error_code ec;
            if (std::filesystem::exists(c, ec)) return std::filesystem::absolute(c, ec).string();
        }
        return std::string();
    }();
    // The analyser prints a progress line every minute of content it has sampled; silence this long
    // means the tail of a CDN file stopped arriving (the same throttling the encoder is guarded against).
    const int creditsStallSec = prepEnvInt("UMP_CREDITS_STALL_SEC", 180);
    const std::string creditsManifest = (gwCacheRoot() / "credits.json").string();
    ump::CreditsIndex credits(
        creditsManifest,
        [&](const std::string &key, const std::string &source, const std::string &ua, const std::string &referer) {
            ump::CreditsIndex::Result r;
            if (creditsScript.empty() || pythonExe.empty()) {
                r.error = "no analyser (need tools/detect_credits.py and a Python with PyAV + numpy)";
                return r;
            }
            // The local copy beats any URL: ~3 s off the disk against a Range-walk of the CDN's tail.
            std::string src = source;
            if (std::string pf = prepared.readyFile(key); !pf.empty())
                src = (std::filesystem::path(preparedDir) / pf).string();
            else if (std::string cf = rawCache.doneFile(key); !cf.empty())
                src = (std::filesystem::path(rawCacheDir) / cf).string();   // the original, off this disk
            if (src.empty()) { r.error = "no source to analyse"; return r; }
            std::vector<std::string> args{creditsScript, "--src", src};
            if (!ua.empty())      { args.emplace_back("--ua"); args.emplace_back(ua); }
            if (!referer.empty()) { args.emplace_back("--referer"); args.emplace_back(referer); }
            std::vector<std::string> env;
            if (!pythonPath.empty()) env.push_back("PYTHONPATH=" + pythonPath);
            std::string lastErr;
            bool answered = false;
            const int rc = ump::runProcess(pythonExe, args, [&](const std::string &line) {
                if (line.rfind("progress ", 0) == 0) return;
                // `credits ... trail=<s> v=<n>` / `none <dur> reason=.. v=<n>` (Credits.h has the grammar;
                // the detector version decides whether a "none" is final, trail= becomes trailingMs).
                if (ump::CreditsIndex::parseDetectorLine(line, r)) {
                    answered = true;
                } else {
                    lastErr = line;
                    std::cout << "credits: " << line << std::endl;
                }
            }, /*lowPriority=*/true, env, /*stallMs=*/1000LL * creditsStallSec);
            if (rc == ump::kStalledExitCode) { r.error = "analyser went silent and was killed"; return r; }
            if (rc != 0 || !answered) {
                r.error = lastErr.empty() ? ("analyser exited " + std::to_string(rc)) : lastErr;
                return r;
            }
            r.ok = true;
            return r;
        });
    std::cout << "Credits: " << creditsManifest
              << (envOff("UMP_CREDITS") ? std::string(", ANALYSER OFF (UMP_CREDITS=0)")
                  : creditsScript.empty() || pythonExe.empty()
                      ? std::string(", ANALYSER OFF — needs tools/detect_credits.py and a Python with PyAV + numpy")
                      : ", via " + creditsScript)
              << std::endl;
    // ---- where the opening is (server/Intro.h + tools/detect_intro.py) -----------------------------
    // The title sequence, the distributor's leader and the "previously on", found by comparing an
    // episode's frames with its siblings' — «Пропустить интро» lands on the real thing, and skips it
    // on its own when the viewer asked for that. Only ever hashed from a copy on this disk.
    const std::string introScript = [] {
        if (const char *p = std::getenv("UMP_INTRO_SCRIPT"); p && *p) return std::string(p);
        for (const char *c : { "tools/detect_intro.py", "../tools/detect_intro.py",
                               "../../tools/detect_intro.py" }) {
            std::error_code ec;
            if (std::filesystem::exists(c, ec)) return std::filesystem::absolute(c, ec).string();
        }
        return std::string();
    }();
    // Hashing prints a progress line every two minutes of content (a few seconds of wall clock even
    // on a 1080p file); this long without one means the file stopped coming off the disk.
    const int introStallSec = prepEnvInt("UMP_INTRO_STALL_SEC", 300);
    const std::string introManifest = (gwCacheRoot() / "intro.json").string();
    const std::string introStreams = (gwCacheRoot() / "intro_streams").string();
    ump::IntroIndex intro(
        introManifest, introStreams,
        [&](const std::string &key, const std::string &source, const std::string &ua, const std::string &referer,
            const std::vector<std::string> &siblings) {
            ump::IntroIndex::Result r;
            if (introScript.empty() || pythonExe.empty()) {
                r.error = "no detector (need tools/detect_intro.py and a Python with PyAV + numpy)";
                return r;
            }
            std::error_code ec;
            const bool hashed = std::filesystem::exists(
                std::filesystem::path(introStreams) / (ump::IntroIndex::sanitize(key) + ".json"), ec);
            std::string src = source;
            if (!hashed) {
                // The whole file is read once: a local copy or nothing (the CDN is never read for this).
                if (std::string pf = prepared.readyFile(key); !pf.empty())
                    src = (std::filesystem::path(preparedDir) / pf).string();
                else if (std::string cf = rawCache.doneFile(key); !cf.empty())
                    src = (std::filesystem::path(rawCacheDir) / cf).string();
                if (src.empty() || src.rfind("http://", 0) == 0 || src.rfind("https://", 0) == 0) {
                    r.error = "no local copy to hash yet";
                    return r;
                }
            }
            std::vector<std::string> args{introScript, "--key", key, "--store", introStreams};
            if (!hashed)           { args.emplace_back("--src"); args.emplace_back(src); }
            if (!siblings.empty()) {
                std::string joined;
                for (const auto &s : siblings) { if (!joined.empty()) joined += ","; joined += s; }
                args.emplace_back("--siblings"); args.emplace_back(joined);
            }
            if (!ua.empty())      { args.emplace_back("--ua"); args.emplace_back(ua); }
            if (!referer.empty()) { args.emplace_back("--referer"); args.emplace_back(referer); }
            std::vector<std::string> env;
            if (!pythonPath.empty()) env.push_back("PYTHONPATH=" + pythonPath);
            std::string lastErr;
            bool answered = false;
            const int rc = ump::runProcess(pythonExe, args, [&](const std::string &line) {
                if (line.rfind("progress ", 0) == 0) return;
                if (ump::IntroIndex::parseDetectorLine(line, r)) {
                    answered = true;
                } else {
                    lastErr = line;
                    std::cout << "intro: " << line << std::endl;
                }
            }, /*lowPriority=*/true, env, /*stallMs=*/1000LL * introStallSec);
            if (rc == ump::kStalledExitCode) { r.error = "detector went silent and was killed"; return r; }
            if (rc != 0 || !answered) {
                r.error = lastErr.empty() ? ("detector exited " + std::to_string(rc)) : lastErr;
                return r;
            }
            r.ok = true;
            return r;
        });
    std::cout << "Intro: " << introManifest << ", streams in " << introStreams
              << (introScript.empty() || pythonExe.empty()
                      ? std::string(", DETECTOR OFF — needs tools/detect_intro.py and a Python with PyAV + numpy")
                      : ", via " + introScript)
              << std::endl;
    // A finished conversion is the best moment to look for the credits: the file is on this disk and
    // the episode is the one the user is about to reach. Same for the opening.
    prepared.setOnReady([&](const std::string &key, const std::string &id, int s, int e) {
        if (g_shuttingDown.load()) return;
        credits.request(key, id, s, e, "", "", "");
        intro.request(key, id, s, e, "", "", "");
    });
    // Same moment for a raw look-ahead copy: on this disk, and the episode the user reaches next.
    rawCache.setOnDone([&](const std::string &key, const std::string &id, int s, int e, const std::string &path) {
        std::cout << "cache: finished s" << s << "e" << e << " (" << key << ")" << std::endl;
        if (g_shuttingDown.load() || s <= 0 || e <= 0) return;
        credits.request(key, id, s, e, path, "", "");
        intro.request(key, id, s, e, path, "", "");
    });
    // Copies converted before this existed: analyse them once at startup (a few seconds each, one at a
    // time, low priority) so the card is right on the episodes already in the cache. The opening index
    // takes every local copy — prepared and raw — in episode order, so each show's siblings arrive in
    // sequence and the re-compares (Intro.h) stay few.
    for (const auto &en : prepared.list())
        if (en.value("status", std::string()) == "ready")
            credits.request(en.value("key", std::string()), en.value("id", std::string()),
                            en.value("s", 0), en.value("e", 0), "", "", "");
    {
        std::vector<std::tuple<std::string, int, int, std::string, std::string>> local;   // series, s, e, key, id
        for (const auto &en : prepared.list())
            if (en.value("status", std::string()) == "ready" && en.value("s", 0) > 0)
                local.emplace_back(ump::IntroIndex::seriesOf(en.value("key", std::string())), en.value("s", 0), en.value("e", 0),
                                   en.value("key", std::string()), en.value("id", std::string()));
        for (const auto &en : rawCache.list())
            if (en.value("status", std::string()) == "done" && en.value("s", 0) > 0)
                local.emplace_back(ump::IntroIndex::seriesOf(en.value("key", std::string())), en.value("s", 0), en.value("e", 0),
                                   en.value("key", std::string()), en.value("id", std::string()));
        std::sort(local.begin(), local.end());
        for (const auto &[series, s, e, key, id] : local)
            intro.request(key, id, s, e, "", "", "");
    }

    // Server-side parental gate (#4): a hard cap (UMP_PARENTAL_MAXAGE) enforced as a FLOOR on /api/catalog
    // AND a reject in /api/streams + /api/download — so the kids limit holds even if the client never sends
    // ?maxAge or hits a stream id directly. Unlock to adult mode in-memory via POST /api/parental/unlock
    // (PIN = UMP_PARENTAL_PIN when set); re-locks on /api/parental/lock or restart.
    int parentalMaxAge = -1;   // -1 = feature off
    if (const char *pm = std::getenv("UMP_PARENTAL_MAXAGE")) { try { parentalMaxAge = std::stoi(pm); } catch (...) {} }
    const std::string parentalPin = std::getenv("UMP_PARENTAL_PIN") ? std::getenv("UMP_PARENTAL_PIN") : std::string();
    auto parentalUnlocked = std::make_shared<std::atomic<bool>>(false);
    auto parentalCap = [parentalMaxAge, parentalUnlocked]() -> int {
        return (parentalMaxAge < 0 || parentalUnlocked->load()) ? std::numeric_limits<int>::max() : parentalMaxAge;
    };
    // A title's age on the Russian scale, -1 = unrated: its source's own label when it has one (an .nfo
    // <mpaa>), else the TMDB certificate the age-rating pass found (server/AgeRatings.h).
    auto ageOfTitle = [&](const std::string &id, const json &t) -> int {
        const int own = umpgw::ageFromLabel(t.is_object() ? t.value("age", std::string()) : std::string());
        return own >= 0 ? own : ageRatings.ageOfId(id);
    };
    // Age rating of a catalog id from the live snapshot (0 = unknown/unrated → always allowed).
    auto titleAgeOf = [&](const std::string &id) -> int {
        const auto sp = getSnap();
        if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
            const auto &ts = sp->parsed["titles"];
            if (ts.contains(id) && ts[id].is_object()) return std::max(0, ageOfTitle(id, ts[id]));
        }
        return 0;
    };

    // ---- kids mode (server/KidsList.h) ------------------------------------------------------------
    // A request whose ?profile= names an isKids profile sees ONLY the kids list. kidsCapFor answers that
    // profile's cap (its maxAge; 0+ when it has none), nullopt for every other request.
    umpgw::KidsList kidsList((gwStateRoot() / "kids_list.json").string());
    // Stage 6: the YouTube channels and song playlists a grown-up allowed (server/KidsMedia.h).
    umpgw::KidsMedia kidsMedia((gwStateRoot() / "kids_media.json").string());
    // «Попросить у взрослых»: what the child asked Трой for, and the grown-ups' answers (server/KidsAsk.h).
    umpgw::KidsTimeStore kidsTime((gwStateRoot() / "kids_time.json").string());
    umpgw::KidsPlayback kidsPlayback((gwStateRoot() / "kids_playback.json").string());
    umpgw::KidsAsks kidsAsks((gwStateRoot() / "kids_asks.json").string());
    umpgw::PinGuard pinGuard;
    // The profile is ?profile= when a request names one, else the X-UMP-Profile header the TV puts on
    // every request (client GatewayAuth.h) — so routes that never took a profile parameter are covered too.
    auto kidsCapFor = [&](const httplib::Request &req) -> std::optional<int> {
        std::string pid = req.has_param("profile") ? req.get_param_value("profile")
                                                   : umpgw::kidsPercentDecode(req.get_header_value("X-UMP-Profile"));
        if (pid.empty()) return std::nullopt;
        std::lock_guard<std::mutex> lk(profilesMutex);
        for (const auto &p : profiles)   // id OR display name, as profileCapFor (the clients send the name)
            if (p.is_object() && (p.value("id", std::string()) == pid || p.value("name", std::string()) == pid)) {
                if (!p.value("isKids", false)) return std::nullopt;
                if (p.contains("maxAge") && p["maxAge"].is_number_integer() && p["maxAge"].get<int>() >= 0)
                    return p["maxAge"].get<int>();
                return 0;
            }
        return std::nullopt;
    };
    auto childIdFor = [&](const httplib::Request &req) {
        const auto who=req.has_param("profile") ? req.get_param_value("profile") :
                                           umpgw::kidsPercentDecode(req.get_header_value("X-UMP-Profile"));
        std::lock_guard lock(profilesMutex);
        for (const auto &p : profiles)
            if (p.value("isKids",false) && (p.value("id",std::string())==who || p.value("name",std::string())==who))
                return p.value("id",std::string());
        return std::string();
    };
    // A decision is filed under the IMDb tconst when the title has one (stable across rebuilds), else its id.
    auto kidsKeyOf = [](const std::string &id, const json &t) {
        const std::string tc = t.is_object() ? t.value("imdbId", std::string()) : std::string();
        return umpgw::isTconst(tc) ? tc : id;
    };
    auto kidsVerdictOf = [&](int cap, const std::string &id, const json &t) {
        int decision = kidsList.decision(kidsKeyOf(id, t));
        if (!decision) decision = kidsList.decision(id);
        if (!t.is_object()) return umpgw::kidsVerdict(-1, false, decision, cap);   // not in the catalog
        return umpgw::kidsVerdict(ageOfTitle(id, t), umpgw::kidsGenre(t.value("genres", json())), decision, cap);
    };
    auto kidsAllowsId = [&](int cap, const std::string &id) {
        const auto sp = getSnap();
        json t;
        if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
            const auto &ts = sp->parsed["titles"];
            if (auto it = ts.find(id); it != ts.end()) t = *it;
        }
        return umpgw::kidsVisible(kidsVerdictOf(cap, id, t));
    };
    // A YouTube video for the kids profile: only of an allowed channel. The kids screen listed it (KidsMedia
    // remembers what it listed), or YouTube says whose it is — a video never listed is looked up first.
    auto kidsVideoAllowed = [&](const std::string &vid) -> bool {
        switch (kidsMedia.video(vid)) {
            case umpgw::KidsMedia::VideoKnown::Yes: return true;
            case umpgw::KidsMedia::VideoKnown::No:  return false;
            case umpgw::KidsMedia::VideoKnown::Unknown: break;
        }
        if (!umpgw::KidsMedia::validVideoId(vid) || !youtube->enabled()) return false;
        const auto v = youtube->video(vid);
        if (!v || !kidsMedia.hasChannel(v->channelId)) return false;
        kidsMedia.noteVideos(v->channelId, {vid});
        return true;
    };
    // The one check for every route that hands out a title: the house-wide cap, then the kids list for a
    // kids profile (a grown-up's «Разрешить детям» beats the profile's age), else the profile's own cap.
    // For a kids profile a YouTube video («ytv_») plays only from an allowed channel and YouTube Music
    // («ytm_») only as an allowed playlist or album — never a song's radio (stage 6).
    auto blockedFor = [&](const httplib::Request &req, const std::string &id) -> bool {
        if (titleAgeOf(id) > parentalCap()) return true;
        if (const auto cap = kidsCapFor(req)) {
            if (id.rfind("ytv_", 0) == 0) return !kidsVideoAllowed(id.substr(4));
            if (id.rfind("ytm_", 0) == 0) return !kidsMedia.hasSong(id);
            return !kidsAllowsId(*cap,id) && !kidsPlayback.visible(childIdFor(req),id,req.get_param_value("viewSession"));
        }
        return titleAgeOf(id) > profileCapFor(req);
    };
    // Every PIN goes through here, so wrong guesses count towards one lock per PIN (PinGuard). `want` is
    // what is stored (a hash, or the plain UMP_PARENTAL_PIN), `got` the same form of what was sent.
    // 0 = accepted (or no PIN set), -1 = wrong PIN, N > 0 = locked: try again in N seconds — even with
    // the right PIN, or the lock would only slow a guesser down by the wrong ones.
    // Three wrong PINs in a row on a profile — on the kids one, someone tried to leave kids mode or change what the
    // child may watch: /api/kids/time carries when it last happened and how often today, and Home Assistant tells the
    // grown-ups' phone (tools/ha/kids-mode.*.yaml, the plan's mockup 4).
    std::mutex pinAlarmMu;
    std::string pinAlarmDate;
    int pinAlarmCount = 0;
    long long pinAlarmAtMs = 0;
    const std::string pinAlarmClock = envStr("UMP_KIDS_CLOCK");
    auto pinTry = [&](const std::string &who, const std::string &want, const std::string &got) -> int {
        if (want.empty()) return 0;
        if (const int w = pinGuard.waitSec(who, nowMs()); w > 0) return w;
        if (got != want) {
            if (pinGuard.fail(who, nowMs())) {
                std::cout << "PIN: three wrong PINs for " << who << " - locked for a minute" << std::endl;
                if (who.rfind("profile:", 0) == 0) {
                    const std::string today = umpgw::kidsNow(pinAlarmClock).date;
                    std::lock_guard<std::mutex> lk(pinAlarmMu);
                    if (pinAlarmDate != today) { pinAlarmDate = today; pinAlarmCount = 0; }
                    ++pinAlarmCount;
                    pinAlarmAtMs = nowMs();
                }
            }
            return -1;
        }
        pinGuard.ok(who);
        return 0;
    };
    auto pinRefuse = [](int r, httplib::Response &res) {   // the answer for a refused pinTry
        if (r > 0) sendJson(res, json{{"error", "слишком много неверных PIN, подождите"}, {"retryAfterSec", r}}, 429);
        else sendError(res, "wrong PIN", 403);
    };
    auto pinHashOf = [](const json &p) {
        return (p.is_object() && p.contains("pinHash") && p["pinHash"].is_string()) ? p["pinHash"].get<std::string>() : std::string();
    };

    httplib::Server server;
    umpgw::HouseholdBackup householdBackup;
    auto householdPost = [&](const char *route, httplib::Server::Handler handler) {
        server.Post(route, householdBackup.writing(std::move(handler)));
    };
    auto householdDelete = [&](const char *route, httplib::Server::Handler handler) {
        server.Delete(route, householdBackup.writing(std::move(handler)));
    };
    server.Post("/api/household/snapshot", [&](const httplib::Request &req, httplib::Response &res) {
        if (req.remote_addr.rfind("127.",0) != 0 && req.remote_addr != "::1") {
            sendError(res,"Local backup only",403); return;
        }
        try { sendJson(res, householdBackup.snapshot(gwStateRoot())); }
        catch (const std::exception &) { sendError(res,"Не удалось прочитать семейные данные",503); }
    });
    // Socket and thread settings (perf 03.11.2026, metrics G6/G9 in the gateway notes):
    // - TCP_NODELAY: a file answer goes out as headers, then 1 MiB slices (see the post-routing handler
    //   below). Nagle held the tail of each slice — and the whole body of a small file (a poster under
    //   /local, a /show page) — until the client ACKed the previous segment, which a client that delays its
    //   ACKs answers 40–200 ms later. Every write here is a whole slice or a whole answer anyway.
    // - The accept loop: on Windows httplib waits for a connection in 1 ms select() slices, i.e. the gateway
    //   woke ~1000 times a second doing nothing. A connection still wakes it at once; the slice only bounds
    //   how soon a stop() is noticed.
    // - The pool: httplib starts hardware_concurrency-1 threads (31 on this PC) and grows to 4x that on
    //   demand; 8 resident threads cover the steady load (the TV's long-poll and keep-alive, troy_show,
    //   troy_3d), bursts still get dynamic threads, which exit after 3 idle seconds.
    // The keep-alive check (CPPHTTPLIB_KEEPALIVE_TIMEOUT_CHECK_INTERVAL_USECOND, server/CMakeLists.txt) was
    // the same story per idle kept-alive connection: 100 wakeups a second for its 5 s.
    server.set_tcp_nodelay(true);
    server.set_idle_interval(1, 0);
    server.new_task_queue = [] { return new httplib::ThreadPool(8, 124); };
    g_corsOrigin = std::getenv("UMP_CORS_ORIGIN") ? std::getenv("UMP_CORS_ORIGIN") : std::string();   // #44
    server.set_payload_max_length(1024 * 1024);   // #44: cap request bodies at 1 MiB (all our POSTs are tiny JSON)
    // Uncaught exception in a handler → a consistent JSON 500 (was a bodyless 500) (#42).
    server.set_exception_handler([](const httplib::Request &, httplib::Response &res, std::exception_ptr ep) {
        std::string msg = "internal error";
        try { if (ep) std::rethrow_exception(ep); } catch (const std::exception &ex) { msg = ex.what(); } catch (...) {}
        res.status = 500; applyCors(res);
        res.set_content(json{{"error", "internal error"}, {"detail", msg}}.dump(), "application/json");
    });

    // Single pre-routing gate (#44 rate-limit + #5 token). Runs on EVERY request before routing:
    //   1) per-IP rate limit on mutating methods (POST/DELETE/PUT) — a fixed window, so a runaway script
    //      can't hammer /api/download etc.;
    //   2) same-origin gate on those same methods — see crossSiteRequest();
    //   3) optional access token (UMP_TOKEN): protects every route + mount except the two human HTML pages
    //      (GET / , /remote) and the phone-remote relay (/api/remote*), so the zero-config phone pad works.
    const std::string token = std::getenv("UMP_TOKEN") ? std::getenv("UMP_TOKEN") : std::string();
    struct RateState { std::mutex m; std::map<std::string, std::pair<long long, int>> hits; };
    auto rate = std::make_shared<RateState>();
    const int rateMax = 60; const long long rateWinMs = 10000;   // 60 mutating requests / 10s / IP
    server.set_pre_routing_handler([token, rate, rateMax, rateWinMs, &kidsCapFor, &hddKeepWarm](const httplib::Request &req, httplib::Response &res) {
        // For the HDD keep-warm: what a TV asks (its app long-polls the remote queue all the time it runs; the
        // PC's own tools ask over loopback), and what reads the disk anyway.
        if (hddKeepWarm.on()) {
            const bool loopback = req.remote_addr.rfind("127.", 0) == 0 || req.remote_addr == "::1";
            if (!loopback && (req.path == "/api/remote/poll" || req.path == "/api/streams" || req.path == "/api/progress"))
                hddKeepWarm.noteTv();
            if (req.path.rfind("/local/", 0) == 0) hddKeepWarm.noteDiskRead();
        }
        if (req.method == "POST" || req.method == "DELETE" || req.method == "PUT") {
            std::lock_guard<std::mutex> lk(rate->m);
            auto &h = rate->hits[req.remote_addr];
            const long long now = nowMs();
            if (now - h.first > rateWinMs) { h.first = now; h.second = 0; }
            if (++h.second > rateMax) {
                res.status = 429; applyCors(res);
                res.set_content("{\"error\":\"rate limited\"}", "application/json");
                return httplib::Server::HandlerResponse::Handled;
            }
        }
        // Same-origin gate, on the SAME set of methods and deliberately BEFORE the token check, so a
        // blocked cross-site attempt always reports the same reason instead of 401-vs-403 depending on
        // whether a token happens to be configured. Applied here rather than per-handler: there are 22
        // mutating routes and the next one added would have been forgotten. (GET /api/streams?alt= used
        // to be named here too — it handed a magnet to TorrServer; it only answers 410 now.)
        if (req.method == "POST" || req.method == "DELETE" || req.method == "PUT" || req.method == "PATCH") {
            if (crossSiteRequest(req)) {
                res.status = 403; applyCors(res);
                res.set_content("{\"error\":\"cross-site request blocked\"}", "application/json");
                return httplib::Server::HandlerResponse::Handled;
            }
        }
        if (!token.empty()) {
            const std::string &p = req.path;
            const bool exempt = p == "/" || p == "/remote" || p == "/app";
            if (!exempt) {
                const std::string got = req.get_header_value("X-UMP-Token");
                const std::string q = req.has_param("token") ? req.get_param_value("token") : std::string();
                const auto media = umpgw::publicSetting("UMP_MEDIA_TOKEN");
                const bool fileRead = (req.method == "GET" || req.method == "HEAD") &&
                    (p.starts_with("/conv/") || p.starts_with("/dl/") || p.starts_with("/cache/") || p.starts_with("/local/") || p.starts_with("/music/"));
                const bool mediaAccess = fileRead && !media.empty() && req.get_param_value("media_token") == media;
                if (got != token && q != token && !mediaAccess) {
                    res.status = 401; applyCors(res);
                    res.set_content("{\"error\":\"unauthorized\"}", "application/json");
                    return httplib::Server::HandlerResponse::Handled;
                }
            }
        }
        // Kids mode: a kids profile reaches only the routes its screens use (umpgw::kidsRouteOpen) —
        // fail-closed, so a route added later stays shut for children until it is listed on purpose.
        if (req.path.rfind("/api/", 0) == 0 && !umpgw::kidsRouteOpen(req.path) && kidsCapFor(req)) {
            res.status = 403; applyCors(res);
            res.set_content(json{{"error", "недоступно в детском режиме"}, {"kids", true}}.dump(), "application/json");
            return httplib::Server::HandlerResponse::Handled;
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });
    if (!token.empty()) std::cout << "Gateway access token required (UMP_TOKEN set)" << std::endl;

    // The folders served as files, in httplib's order (its first matching mount wins): the post-routing
    // handler below reads their bodies with ReadFile (server/FileServe.h).
    std::vector<std::pair<std::string, std::string>> fileMounts;
    auto mount = [&](const std::string &at, const std::string &dir) {
        if (!server.set_mount_point(at, dir)) return false;
        fileMounts.emplace_back(at, dir);
        return true;
    };
    mount("/dl", downloadsDir);   // Range-capable static serving of downloaded files
    mount("/conv", preparedDir);   // prepared (re-encoded) copies, same Range serving
    mount("/cache", rawCacheDir);  // raw look-ahead copies (the original bytes), same Range serving
    // Content-Type of the video files these mounts serve. httplib knows .mp4 but not .avi/.mkv, which
    // went out as application/octet-stream. ExoPlayer orders its extractors by the response's
    // Content-Type before the URL's extension (FileTypes), so the right type puts the AVI/Matroska
    // extractor first instead of sniffing through the list; libVLC/libavformat take it as a probe hint
    // too. Its lookup is case-sensitive: both spellings of the extensions a user's own files carry.
    for (const auto &[ext, mime] : std::initializer_list<std::pair<const char *, const char *>>{
             {"avi", "video/x-msvideo"}, {"mkv", "video/x-matroska"}, {"mp4", "video/mp4"},
             {"m4v", "video/mp4"}, {"mov", "video/quicktime"}, {"ts", "video/mp2t"}}) {
        std::string up = ext;
        for (auto &c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        server.set_file_extension_and_mimetype_mapping(ext, mime);
        server.set_file_extension_and_mimetype_mapping(up, mime);
    }
    // Register by URL only. set_mount_point checks the root synchronously; SMB may be asleep.
    auto mountMedia = [&](const std::string &prefix, const std::string &root) {
        if (root.empty()) return;
        fileMounts.emplace_back(prefix, root);
        server.Get(prefix + "/(.+)", [root](const httplib::Request &req, httplib::Response &res) {
            const std::string rel = req.matches[1];
            if (rel.find('\\') != std::string::npos || rel.find(':') != std::string::npos ||
                rel.front() == '/' || !httplib::detail::is_valid_path("/" + rel)) {
                res.status = 403;
                return;
            }
            const auto path = std::filesystem::path(root) / rel;
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec)) { res.status = 404; return; }
            res.set_file_content(path.string());
        });
    };
    mountMedia("/local", localMediaDir);
    mountMedia("/music", envStr("UMP_MUSIC_DIR"));
    // «Трой, построй график / сделай PDF / покажи код»: tools/troy_show (Claude API on this PC) drops each
    // result into <data>/show/<job>/ and sends the TV the remote action `show` with these paths. Only this
    // one folder is served; httplib refuses paths that climb out of a mount point.
    {
        std::filesystem::path showDir = gwCacheRoot() / "show";
        std::error_code sec;
        std::filesystem::create_directories(showDir, sec);
        mount("/show", showDir.string());
    }
    // Трой 3D, the direct picture: /show/kv3d/<session>/direct relays the encoder's frames as they come from
    // tools/troy_3d (GET /live/<session> on this PC, loopback only) to the TV, which feeds them to MediaCodec
    // itself (APK 101+, UmpLiveDirect). The HLS of the same session in /show/kv3d/<session>/ keeps the TV
    // ~2 s behind the PC (0.5 s segments + a playlist re-read once a second; measured 10.11.2026), and a
    // remote key answered that late. Relayed here rather than served by the service on its own port: the TV
    // already reaches this one, and no firewall rule is needed. Not a file, so httplib's mount lookup above
    // passes it on to this route. A session the service does not have answers 404 (the TV then plays the HLS).
    {
        std::string addr = envStr("UMP_TROY3D_ADDR");
        if (addr.empty()) addr = "127.0.0.1:8196";
        const auto colon = addr.rfind(':');
        const std::string liveHost = colon == std::string::npos ? addr : addr.substr(0, colon);
        int livePort = 8196;
        if (colon != std::string::npos) { try { livePort = std::stoi(addr.substr(colon + 1)); } catch (...) {} }
        server.Get(R"(/show/kv3d/([A-Za-z0-9_-]{1,40})/direct)", [liveHost, livePort](const httplib::Request &req, httplib::Response &res) {
            const std::string path = "/live/" + req.matches[1].str();
            {
                httplib::Client probe(liveHost, livePort);
                probe.set_connection_timeout(1, 0);
                probe.set_read_timeout(2, 0);
                const auto r = probe.Get(path + "?probe=1");
                if (!r || r->status != 200) {
                    res.status = 404;
                    res.set_content("{\"error\":\"no such live stream\"}", "application/json");
                    return;
                }
            }
            res.set_header("Cache-Control", "no-store");
            res.set_chunked_content_provider("application/octet-stream",
                [liveHost, livePort, path, who = req.remote_addr](size_t, httplib::DataSink &sink) {
                    httplib::Client up(liveHost, livePort);
                    up.set_connection_timeout(1, 0);
                    up.set_read_timeout(10, 0);      // the encoder sends 60 frames a second; 10 s of silence = gone
                    up.set_tcp_nodelay(true);
                    up.Get(path, httplib::Headers{{"X-Live-For", who}},
                           [&sink](const char *data, size_t len) {
                               return sink.is_writable() && sink.write(data, len);   // false ends the upstream too
                           });
                    sink.done();
                    return true;
                });
        });
    }
    // Every file above (the mounts and /local's set_file_content) goes out 1 MiB per send(). httplib hands
    // the whole requested range of its mmap to ONE send(), and for a file on the router's SMB share Windows
    // faults that entire range in before the first body byte leaves: a screensaver piece (1.2-1.6 GB,
    // `bytes=0-`) answered its headers at once and its body 12-23 s later, on every start, and ExoPlayer's
    // 15 s read timeout fired on most of them (tv_debug.log 27.10.2026). Each start and each seek also read
    // the whole piece from the router's disk. Stand 28.10.2026, same files, cold: first body byte 16.5 s ->
    // 0.06 s, 1.5 GB -> 10 MB read from the share, 200 MiB at ~89 MB/s. Also keeps send() far below the
    // int it is cast to on Windows (a range over 2 GiB in one call) and notices a closed client within 1 MiB.
    // The post-routing handler runs after httplib has set the file's content provider, before the headers.
    // Each slice waits for the socket with the write timeout, 5 s by default: a player that stops reading
    // with its buffer full (ExoPlayer with 48 MB of a 4K piece, a paused film) had its stream cut every few
    // seconds ("unexpected end of stream", tv_debug.log 28.10.2026 10:29). The single send() blocked for as
    // long as the client kept the connection; an hour of that is kept. A closed connection still ends the
    // response at the next slice (is_peer_alive).
    // A file's slices are read with ReadFile rather than faulted in from httplib's mmap when the very file it
    // opened can be opened again (server/FileServe.h, perf 03.11.2026): the path the mount (or /local's
    // set_file_content) resolved, the same size. Otherwise httplib's provider serves, sliced as before.
    // UMP_FILE_READER=mmap keeps httplib's mmap for every file (the way back, should the router's share
    // disagree with ReadFile).
    server.set_write_timeout(3600, 0);
    const bool readFileSlices = envStr("UMP_FILE_READER") != "mmap";
    server.set_post_routing_handler([mounts = fileMounts, readFileSlices](const httplib::Request &req, httplib::Response &res) {
        if (!res.content_provider_ || res.is_chunked_content_provider_) return;
        if (readFileSlices && req.method != "HEAD") {
            std::string file = res.file_content_path_;
            if (file.empty())
                for (const auto &[at, dir] : mounts)
                    if (req.path.size() > at.size() + 1 && req.path.compare(0, at.size(), at) == 0 && req.path[at.size()] == '/') {
                        file = dir + "/" + req.path.substr(at.size());   // what httplib's handle_file_request opened
                        break;
                    }
            if (!file.empty())
                if (auto reader = umpgw::SliceReader::open(file, res.content_length_)) {
                    res.content_provider_ = [reader](size_t offset, size_t length, httplib::DataSink &sink) {
                        return reader->send(offset, length, sink);
                    };
                    return;
                }
        }
        res.content_provider_ = [inner = std::move(res.content_provider_)](size_t offset, size_t length,
                                                                           httplib::DataSink &sink) {
            return inner(offset, std::min<size_t>(length, 1 << 20), sink);
        };
    });

    // Reject data requests early when the catalog never loaded.
    auto requireCatalog = [&catalog](httplib::Response &res) -> bool {
        if (!catalog.loaded()) {
            sendError(res, "catalog not loaded", 503);
            return false;
        }
        return true;
    };

    // Resolves the catalog the legacy per-title/episode routes should query: in umedia-catalog mode
    // that's the live snapshot's pre-built Catalog (the same sp->searchCat /api/search already reads),
    // so /api/title, /api/episodes etc. agree with what /api/catalog actually serves instead of the
    // static 10-title data/catalog.json demo. Falls back to the demo `catalog` otherwise. `keepAlive`
    // must outlive the returned pointer -- it's what keeps the snapshot (and its searchCat) alive.
    auto resolveCatalog = [&](httplib::Response &res, std::shared_ptr<const CatalogSnapshot> &keepAlive) -> ump::Catalog * {
        if (umediaCatalogMode) {
            keepAlive = getSnap();
            if (!keepAlive->searchCat()->loaded()) { sendError(res, "catalog unavailable", 503); return nullptr; }
            return keepAlive->searchCat();
        }
        if (!requireCatalog(res)) return nullptr;
        return &catalog;
    };

    // ---- health -------------------------------------------------------------
    auto kindStr = [](ump::AdapterKind k) {
        return k == ump::AdapterKind::Audio ? "audio" : (k == ump::AdapterKind::Video ? "video" : "both");
    };
    umpgw::installPublicServices(server, token);
    server.Get("/api/health", [&](const httplib::Request &, httplib::Response &res) {
        const auto sp = getSnap();
        const bool snapEmpty = sp->json.empty() || sp->json.size() < 4;   // "{}" / "" == nothing built
        const int titleCount = (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object())
                             ? static_cast<int>(sp->parsed["titles"].size()) : 0;

        std::string outcome, ytmOutcome; long long atMs = 0, ytmAtMs = 0, ytmNextMs = 0;
        {
            std::lock_guard<std::mutex> lk(obsMutex);
            outcome = rebuildOutcome; atMs = rebuildAtMs;
            ytmOutcome = ytmRefreshOutcome; ytmAtMs = ytmRefreshAtMs; ytmNextMs = ytmRefreshNextMs;
        }

        // Per-adapter: configured(enabled) + build-time reachability (did it contribute any titles?).
        json sourcesArr = json::array();
        bool anySourceEmpty = false;
        for (const auto &a : sources.all()) {
            const int contributed = sp->sourceCounts.count(a->id()) ? sp->sourceCounts.at(a->id()) : 0;
            const bool en = a->enabled();
            if (en && contributed == 0 && a->id() != "demo") anySourceEmpty = true;
            sourcesArr.push_back(json{{"id", a->id()}, {"kind", kindStr(a->kind())},
                                      {"priority", a->priority()}, {"enabled", en}, {"titles", contributed}});
        }

        // Downloads by status.
        json dl = json{{"queued", 0}, {"downloading", 0}, {"done", 0}, {"error", 0}};
        for (const auto &e : downloads.list())
            if (e.is_object()) { const std::string st = e.value("status", std::string()); if (dl.contains(st)) dl[st] = dl[st].get<int>() + 1; }

        // The raw look-ahead cache, informational only: a speculative prefetch that hit a CDN hiccup is
        // not the user's download failing, so it never turns the gateway "degraded".
        json cacheSum = json{{"queued", 0}, {"downloading", 0}, {"done", 0}, {"error", 0}};
        for (const auto &e : rawCache.list())
            if (e.is_object()) { const std::string st = e.value("status", std::string()); if (cacheSum.contains(st)) cacheSum[st] = cacheSum[st].get<int>() + 1; }
        cacheSum["bytes"] = rawCache.bytesOnDisk();
        cacheSum["engine"] = umpgw::engineName(lastEngine.last());

        const bool degraded = (umediaCatalogMode && snapEmpty) || outcome.rfind("failed", 0) == 0 || dl["error"].get<int>() > 0;
        sendJson(res, json{
            {"status", degraded ? "degraded" : "ok"},
            {"degraded", degraded},
            {"umediaCatalogMode", umediaCatalogMode},
            {"catalog", json{{"bytes", sp->json.size()}, {"titles", titleCount}, {"empty", snapEmpty},
                             {"builtAtMs", sp->builtAtMs},
                             {"ageMs", sp->builtAtMs > 0 ? (nowMs() - sp->builtAtMs) : -1},
                             // false = served from a cache this gateway would not build any more (a
                             // rebuild is due — see projectionNow); the stamp says what it was built from
                             {"projection", [&]{ json summary=json::object(); for (const auto &[k,v]:sp->projection.items()) if (k!="localRevisions") summary[k]=v; return summary; }()},
                             {"projectionCurrent", projectionCovers(sp->projection)},
                             {"ytmusicAtMs", sp->ytmusicAtMs}}},   // when its YouTube Music shelf was fetched
            {"rebuild", json{{"outcome", outcome}, {"atMs", atMs}, {"running", rebuilding.load()}}},
            // the shelf refresh between builds; nextMs 0 = not running (source or refresh off)
            {"ytmusicRefresh", json{{"outcome", ytmOutcome}, {"atMs", ytmAtMs}, {"nextMs", ytmNextMs}}},
            // yt-dlp behind YouTube Music: reused links, runs in the last hour, a pause in force (bot check…)
            {"ytdlp", [&] {
                json y = ytResolver->describe();
                y["enabled"] = ytmusic->enabled();
                y["resolver"] = !ytdlpCfg->ytdlpExe.empty() ? ytdlpCfg->ytdlpExe : ytdlpCfg->pythonExe;
                y["cookies"] = !ytdlpCfg->cookiesFile.empty();
                y["jsRuntimes"] = ytdlpCfg->jsRuntimes;
                y["extractorArgs"] = ytdlpCfg->extractorArgs;
                // YtDlpFast.h: the tv_downgraded-only first try; offUntilMs > now = ordinary runs only for now
                y["fast"] = umpgw::YtDlpFastRunner::applies(*ytdlpCfg)
                                ? json{{"args", umpgw::kYtDlpFastArgs}, {"fallbacks", ytFast->fallbacks()},
                                       {"offUntilMs", ytFast->fastOffUntilMs()}}
                                : json(nullptr);
                y["worker"] = umpgw::ytDlpWorkers().describe();   // the warm yt-dlp: jobs, restarts, fallbacks to a process
                if (ytHomeOn) y["homeRoute"] = ytHomeResolver->describe();
                return y;
            }()},
            // how InnerTube metadata went: through UMP_YTMUSIC_PROXY, direct, and how often the proxy gave
            // no answer and a request was repeated directly (proxyDownUntilMs > now = proxy being skipped)
            {"ytmusicHttp", [&] {
                const auto r = ytmusicHttp.routeStats();
                return json{{"proxy", r.proxy}, {"fallbackDirect", r.fallbackDirect}, {"viaProxy", r.viaProxy},
                            {"direct", r.direct}, {"fallbacks", r.fallbacks}, {"proxyDownUntilMs", r.proxyDownUntilMs},
                            {"backend", r.backend}, {"curlRuns", r.curlRuns}};
            }()},
            // the signed-in account (UMP_YTMUSIC_COOKIES): whether its cookies give a session and how many there
            // are — never a value; the file's path is the operator's own setting
            {"ytmusicAccount", [&] {
                if (!ytmAuth) return json{{"configured", false}};
                const auto a = ytmAuth->status();
                const auto sp = getSnap();
                const auto mr = sp->parsed.is_object() ? sp->parsed.find("musicRows") : sp->parsed.end();
                return json{{"configured", true}, {"file", a.path}, {"fileFound", a.fileFound},
                            {"signedIn", a.signedIn}, {"sapisidFrom", a.sapisidFrom}, {"cookies", a.cookies},
                            {"reads", a.reads}, {"loadedAtMs", a.loadedAtMs}, {"error", a.error},
                            {"musicShelves", (mr != sp->parsed.end() && mr->is_array()) ? static_cast<int>(mr->size()) : 0}};
            }()},
            {"sources", sourcesArr},
            {"sourcesAllReachable", !anySourceEmpty},
            {"downloads", dl},
            {"cache", cacheSum},
            {"episodeMeta", epMeta.stats()},
            {"umediaCache", [&] { const auto s = umediaCache.stats();
                                  return json{{"entries", s.entries}, {"bytes", s.bytes}, {"hits", s.hits},
                                              {"joined", s.joined}, {"staleServed", s.staleServed}}; }()},
            {"remoteLongPoll", true},
            {"build", UMP_BUILD_ID}, {"builtAt", UMP_BUILT_AT},
            {"hddKeepWarm", hddKeepWarm.describe()},
            {"mediaDirectory", mediaDirectory.status()},
            {"ageRatings", ageRatings.stats()},
            {"recMeta", recMeta.stats()},
            {"kidsDecisions", kidsList.size()},
            {"kidsMedia", [&] { const json m = kidsMedia.list(); return json{{"channels", m["channels"].size()}, {"songs", m["songs"].size()}}; }()},
        });
    });

    // ---- catalog: simple ----------------------------------------------------
    server.Get("/api/featured", [&](const httplib::Request &, httplib::Response &res) {
        if (!requireCatalog(res)) return;
        sendJson(res, json{{"id", catalog.featuredId()}});
    });

    server.Get("/api/rows", [&](const httplib::Request &req, httplib::Response &res) {
        if (umediaCatalogMode) {
            // The same per-viewer, per-day shelves /api/catalog embeds (Recommendations.h + HomeFeed.h).
            const auto sp = getSnap();
            const json &doc = sp->parsed;
            if (!doc.is_object() || !doc.contains("titles")) { sendError(res, "catalog not loaded", 503); return; }
            const std::string prof = req.has_param("profile") ? req.get_param_value("profile") : std::string();
            uint64_t seed = umpgw::feedSeed(prof, nowMs());
            if (req.has_param("feedSeed")) { try { seed = std::stoull(req.get_param_value("feedSeed")); } catch (...) {} }
            const auto kidsCap = kidsCapFor(req);
            if (kidsCap) {
                std::set<std::string> touched;
                for (const auto &p : progress.recent(1000, prof)) touched.insert(p.id);
                sendJson(res, umpgw::composeHomeRows(doc["titles"], doc.value("homeRows", json::array()), touched, seed));
                return;
            }
            int maxAge = std::min(parentalCap(), profileCapFor(req));
            if (req.has_param("maxAge")) { try { maxAge = std::min(maxAge, std::stoi(req.get_param_value("maxAge"))); } catch (...) {} }
            const auto built = buildFeedForViewer(doc["titles"], doc.value("homeRows", json::array()), prof, seed, maxAge, /*composeHome=*/true);
            sendJson(res, built.feed.homeRows);
            return;
        }
        if (!requireCatalog(res)) return;
        sendJson(res, toJsonArray(catalog.homeRows()));
    });

    server.Get("/api/row", [&](const httplib::Request &req, httplib::Response &res) {
        if (!requireCatalog(res)) return;
        if (!req.has_param("key")) { sendError(res, "missing query param: key", 400); return; }
        sendJson(res, toJsonArray(catalog.rowItems(req.get_param_value("key"))));
    });

    server.Get("/api/title", [&](const httplib::Request &req, httplib::Response &res) {
        if (!req.has_param("id")) { sendError(res, "missing query param: id", 400); return; }
        const std::string qid = req.get_param_value("id");
        std::shared_ptr<const CatalogSnapshot> keepAlive;
        ump::Catalog *cat = resolveCatalog(res, keepAlive);
        if (!cat) return;
        std::optional<ump::Title> t = cat->title(qid);
        if (t) { sendJson(res, toJson(*t)); return; }
        // Playable series_index cards injected into /api/catalog are served here too for consistency.
        if (umediaCatalogMode) {
            const auto pool = getSeriesPool();
            const std::string ck = umpgw::recCatIdKey(qid);
            if (!ck.empty()) {
                if (auto it = pool->allByCatKey.find(ck); it != pool->allByCatKey.end() && it->second.id == qid) {
                    const int age = !it->second.tconst.empty() ? ageRatings.ageOfTc(it->second.tconst) : -1;
                    json card = umpgw::recSeriesCardJson(it->second, age);
                    const std::string host = req.get_header_value("Host");
                    const std::string imghost = host.empty() ? std::string() : ("http://" + host);
                    if (card.contains("poster") && card["poster"].is_string())
                        card["poster"] = umpgw::replaceAllOnce(card["poster"].get<std::string>(), "__IMGHOST__", imghost);
                    sendJson(res, card);
                    return;
                }
            }
        }
        sendError(res, "title not found", 404);
    });

    // On-demand metadata enrichment (#8): given a catalog id, fetch TMDB tagline / cast / director /
    // runtime / US certification by the title's IMDb tconst and return it (does NOT mutate the immutable
    // snapshot — the client merges it into the detail view it's showing). 503 when TMDB is off, 404 when
    // the title carries no tconst to look up by.
    server.Get("/api/title/enrich", [&](const httplib::Request &req, httplib::Response &res) {
        if (!tmdb->enabled()) { sendError(res, "TMDB not configured", 503); return; }
        if (!req.has_param("id")) { sendError(res, "missing query param: id", 400); return; }
        const std::string id = req.get_param_value("id");
        std::string tconst, type;
        {
            auto sp = getSnap();
            if (sp && sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
                const json &titles = sp->parsed["titles"];
                if (titles.contains(id) && titles[id].is_object()) {
                    tconst = titles[id].value("imdbId", std::string());
                    type = titles[id].value("type", std::string());
                }
            }
            if (tconst.empty() && umediaCatalogMode) {
                const auto pool = getSeriesPool();
                const std::string ck = umpgw::recCatIdKey(id);
                if (!ck.empty())
                    if (auto it = pool->allByCatKey.find(ck); it != pool->allByCatKey.end()) {
                        tconst = it->second.tconst;
                        type = "series";
                    }
            }
        }
        if (tconst.empty()) { sendError(res, "title not found or has no IMDb id to enrich by", 404); return; }
        auto d = tmdb->details(tconst, type == "series");
        if (!d) { sendError(res, std::string("TMDB lookup failed: ") + sourceErrorStr(d.error()), 502); return; }
        sendJson(res, json{
            {"id", id}, {"imdbId", tconst}, {"tmdbId", d->tmdbId},
            {"tagline", d->tagline}, {"overview", d->overview},
            {"certification", d->certification}, {"runtimeMin", d->runtimeMin},
            {"cast", d->cast}, {"directors", d->directors},
        });
    });

    server.Get("/api/byType", [&](const httplib::Request &req, httplib::Response &res) {
        if (!req.has_param("type")) { sendError(res, "missing query param: type", 400); return; }
        std::shared_ptr<const CatalogSnapshot> keepAlive;
        ump::Catalog *cat = resolveCatalog(res, keepAlive);
        if (!cat) return;
        sendJson(res, toJsonArray(cat->byType(req.get_param_value("type"))));
    });

    server.Get("/api/continue", [&](const httplib::Request &, httplib::Response &res) {
        std::shared_ptr<const CatalogSnapshot> keepAlive;
        ump::Catalog *cat = resolveCatalog(res, keepAlive);
        if (!cat) return;
        // NOTE: in umedia-catalog mode this is always [] today -- buildUmediaCatalog doesn't surface
        // ProgressStore-tracked watch state into the snapshot's "continue" list yet. Real per-title
        // progress still exists (see /api/progress); it's just not folded into a resume row here.
        sendJson(res, toJsonArray(cat->continueItems()));
    });

    server.Get("/api/episodes", [&](const httplib::Request &req, httplib::Response &res) {
        if (!req.has_param("id")) { sendError(res, "missing query param: id", 400); return; }
        if (!req.has_param("s")) { sendError(res, "missing query param: s", 400); return; }
        int season = 0;   // a non-integer season must 400, not throw a 500 out of the handler
        try { season = std::stoi(req.get_param_value("s")); } catch (...) { sendError(res, "param s must be an integer", 400); return; }
        std::shared_ptr<const CatalogSnapshot> keepAlive;
        ump::Catalog *cat = resolveCatalog(res, keepAlive);
        if (!cat) return;
        sendJson(res, toJsonArray(cat->episodes(req.get_param_value("id"), season)));
    });

    server.Get("/api/dubs", [&](const httplib::Request &, httplib::Response &res) {
        std::shared_ptr<const CatalogSnapshot> keepAlive;
        ump::Catalog *cat = resolveCatalog(res, keepAlive);
        if (!cat) return;
        sendJson(res, toJsonArray(cat->dubs()));
    });

    server.Get("/api/sources", [&](const httplib::Request &, httplib::Response &res) {
        std::shared_ptr<const CatalogSnapshot> keepAlive;
        ump::Catalog *cat = resolveCatalog(res, keepAlive);
        if (!cat) return;
        sendJson(res, json(cat->sources()));
    });

    // Per-source reachability (I10): which configured adapters actually contributed to the live catalog.
    // Build-time (not a live probe — so it never hangs): an enabled adapter with 0 titles is down or
    // misconfigured; re-run POST /api/catalog/rebuild to re-probe. ok is null for a disabled adapter.
    server.Get("/api/sources/health", [&](const httplib::Request &, httplib::Response &res) {
        const auto sp = getSnap();
        json out = json::array();
        for (const auto &a : sources.all()) {
            const bool en = a->enabled();
            const int contributed = sp->sourceCounts.count(a->id()) ? sp->sourceCounts.at(a->id()) : 0;
            out.push_back(json{
                {"id", a->id()}, {"kind", kindStr(a->kind())}, {"priority", a->priority()},
                {"enabled", en}, {"titles", contributed},
                {"ok", en ? json(contributed > 0 || a->id() == "demo") : json(nullptr)},
            });
        }
        sendJson(res, json{{"sources", out}, {"builtAtMs", sp->builtAtMs}});
    });

    // Config introspection (#28): what config did the running gateway actually see? Reports paths, flags,
    // budgets and per-adapter env presence — secret-valued vars as a boolean "set", NEVER their value.
    server.Get("/api/config", [&](const httplib::Request &, httplib::Response &res) {
        auto envSet = [](const char *k) { const char *v = std::getenv(k); return v && *v; };
        auto envInt = [](const char *k, int d) { if (const char *v = std::getenv(k)) { try { return std::stoi(v); } catch (...) {} } return d; };
        // Per-adapter: enabled + which configuring env vars are set vs missing (values never echoed).
        struct Src { const char *id; std::vector<const char *> keys; };
        const std::vector<Src> srcs = {
            {"umedia", {}},
            {"jellyfin", {"UMP_JELLYFIN_URL", "UMP_JELLYFIN_KEY"}}, {"emby", {"UMP_EMBY_URL", "UMP_EMBY_KEY"}},
            {"plex", {"UMP_PLEX_URL", "UMP_PLEX_TOKEN"}}, {"xtream", {"UMP_XTREAM_URL", "UMP_XTREAM_USER", "UMP_XTREAM_PASS"}},
            {"subsonic", {"UMP_SUBSONIC_URL", "UMP_SUBSONIC_USER", "UMP_SUBSONIC_PASS"}},
            {"webdav", {"UMP_WEBDAV_URL", "UMP_WEBDAV_USER", "UMP_WEBDAV_PASS"}},
            {"audiobookshelf", {"UMP_ABS_URL", "UMP_ABS_TOKEN"}},
        };
        json srcArr = json::array();
        for (const auto &s : srcs) {
            auto a = sources.get(s.id);
            json setKeys = json::array(), missing = json::array();
            for (const char *k : s.keys) (envSet(k) ? setKeys : missing).push_back(k);
            srcArr.push_back(json{{"id", s.id}, {"enabled", a ? a->enabled() : false},
                                  {"envSet", setKeys}, {"envMissing", missing}});
        }
        // Enrichers/integrations: presence only.
        json integ = json::object();
        for (const char *k : {"UMP_TMDB_KEY", "UMP_TMDB_RELAY", "UMP_OPENSUBTITLES_KEY", "UMP_TRAKT_CLIENT_ID", "UMP_TRAKT_TOKEN", "UMP_M3U_URL", "UMP_TORZNAB_URL", "UMP_TORRSERVER_URL"})
            integ[k] = envSet(k);
        // Whether the gateway reaches TMDB through the relay (episode names/stills, TMDB images).
        // Presence only: the relay URL carries its access token and is never echoed.
        integ["tmdbRelay"] = !tmdbRelay.empty();
        int cfgPort = envInt("UMP_PORT", 8770);
        if (cfgPort <= 0 || cfgPort >= 65536) cfgPort = 8770;   // mirror the startup clamp so we report the real bound port
        sendJson(res, json{
            {"umediaCatalogMode", umediaCatalogMode},
            {"port", cfgPort},
            {"bind", std::getenv("UMP_BIND") ? std::getenv("UMP_BIND") : "0.0.0.0"},
            {"localMediaDir", localMediaDir},
            {"catalogCachePath", catalogCachePath},
            {"imdbIndexLoaded", imdbData.indexLoaded()},
            {"imdbSeriesIdxLoaded", !imdbSeriesIdx.empty()},
            {"imdbSeriesIdxCount", static_cast<int>(imdbSeriesIdx.size())},
            {"umediaSource", !(std::getenv("UMP_UMEDIA_SOURCE") && std::string(std::getenv("UMP_UMEDIA_SOURCE")) == "0")},
            {"security", json{{"tokenSet", envSet("UMP_TOKEN")}, {"corsOrigin", g_corsOrigin},
                              {"parentalMaxAge", parentalMaxAge}, {"parentalPinSet", !parentalPin.empty()}}},
            {"budgets", json{{"tmdbEnrich", envInt("UMP_TMDB_ENRICH", 25)}, {"imdbResolve", envInt("UMP_IMDB_RESOLVE", 10)},
                             {"imdbResolveSeries", envInt("UMP_IMDB_RESOLVE_SERIES", 8)},
                             {"dlMaxActive", envInt("UMP_DL_MAX_ACTIVE", 2)}, {"dlRetries", envInt("UMP_DL_RETRIES", 3)}}},
            {"sources", srcArr},
            {"integrations", integ},
        });
    });

    // Manual catalog rebuild (I9): pick up newly added local files / a recovered or re-enabled source
    // without restarting the gateway. Guarded so only one runs at a time (409 while running). The work
    // runs on a tracked thread (joined on exit), reusing the contained-failure pattern of the startup build.
    server.Post("/api/catalog/rebuild", [&](const httplib::Request &, httplib::Response &res) {
        if (!umediaCatalogMode) { sendError(res, "rebuild only applies in umedia-catalog mode", 400); return; }
        bool expected = false;
        if (!rebuilding.compare_exchange_strong(expected, true)) { sendError(res, "a rebuild is already running", 409); return; }
        if (manualRebuildThread.joinable()) manualRebuildThread.join();   // the previous one finished (guard was clear)
        setRebuild("running");
        manualRebuildThread = std::thread([&] {
            try {
                auto fresh = buildSnap();
                publishSnap(fresh);
                writeSnapCache(fresh);
                setRebuild("ok");
                std::cout << "Manual catalog rebuild complete (" << fresh->idToRef.size() << " refs)" << std::endl;
            } catch (const std::exception &ex) {
                setRebuild(std::string("failed: ") + ex.what());
                std::cerr << "warning: manual catalog rebuild failed: " << ex.what() << std::endl;
            } catch (...) {
                setRebuild("failed: unknown");
            }
            rebuilding.store(false);
        });
        sendJson(res, json{{"started", true}});
    });

    server.Get("/api/search", [&](const httplib::Request &req, httplib::Response &res) {
        // Optional advanced filters (all combine with the text query, AND-style):
        //   year_min, year_max, min_rating, genre (substring), source (exact), type (movie|series).
        ump::TitleFilter filt;
        auto intParam = [&](const char *k, int def) { try { return req.has_param(k) ? std::stoi(req.get_param_value(k)) : def; } catch (...) { return def; } };
        auto dblParam = [&](const char *k, double def) { try { return req.has_param(k) ? std::stod(req.get_param_value(k)) : def; } catch (...) { return def; } };
        filt.yearMin   = intParam("year_min", 0);
        filt.yearMax   = intParam("year_max", 0);
        filt.minRating = dblParam("min_rating", 0.0);
        filt.genre     = req.has_param("genre")  ? req.get_param_value("genre")  : std::string();
        filt.source    = req.has_param("source") ? req.get_param_value("source") : std::string();
        filt.type      = req.has_param("type")   ? req.get_param_value("type")   : std::string();
        const bool hasFilter = filt.yearMin || filt.yearMax || filt.minRating > 0.0 ||
                               !filt.genre.empty() || !filt.source.empty() || !filt.type.empty();
        if (!req.has_param("q") && !hasFilter) { sendError(res, "missing query param: q (or a filter)", 400); return; }
        const std::string q = req.has_param("q") ? req.get_param_value("q") : std::string();
        // In umedia-catalog mode search the LIVE snapshot (the demo `catalog` member isn't it). The
        // snapshot carries a Catalog pre-built once at swap time (I5), so a query is just a search +
        // filter — no per-request parse/rebuild of the whole catalog.
        if (umediaCatalogMode) {
            const auto sp = getSnap();
            if (!sp->searchCat()->loaded()) { sendError(res, "catalog unavailable", 503); return; }
            sendJson(res, toJsonArray(ump::filterTitles(sp->searchCat()->search(q), filt)));
            return;
        }
        if (!requireCatalog(res)) return;
        sendJson(res, toJsonArray(ump::filterTitles(catalog.search(q), filt)));
    });

    // ---- YouTube Music live search (voice: «Трой, включи …») ----------------
    // The native replacement for the old WebView music search (docs/24). Returns InnerTube hits as
    // {ref,title,artist,kind,poster,playable}; the client (Main.qml `music` action) picks one and opens
    // it through the ordinary /api/streams path, where yt-dlp resolves the audio URL. This is metadata
    // only — plain JSON, no yt-dlp here. An empty q returns the YouTube Music home feed, which the "моя
    // музыка"/likes voice command plays — signed in (UMP_YTMUSIC_COOKIES), the account's liked songs come
    // first. Optional kind=song|album|playlist|any filters the mix (songs come first either way, so `play`
    // can just take the first result).
    // An answer for (q, kind, limit) is kept 10 min, and a search in flight is shared (docs/24 «Музыка по
    // голосу быстрее»): POST /api/remote starts the TV's search the moment HA queues `music` (ytmWarmMusic
    // below), so the TV's own request a moment later gets that answer instead of three more InnerTube
    // round trips. Failures are not kept.
    struct YtmSearchAnswer { int status = 200; std::string error; json body; };
    constexpr long long kYtmSearchKeepMs = 10 * 60 * 1000LL;
    std::mutex ytmSearchMu;
    std::map<std::string, std::pair<long long, std::shared_future<YtmSearchAnswer>>> ytmSearchKept;   // key -> (atMs, answer)
    auto ytmSearchFetch = [&](const std::string &q, const std::string &kind, int limit) -> YtmSearchAnswer {
        // kind "clip": /api/ytmusic/clip's «Videos» search (below), kept and shared the same way since
        // 19.10.2026 — the voice's clip is warmed ahead too (ytmWarmMusic).
        if (kind == "clip") {
            auto v = ytmusic->searchVideos(q);
            if (!v) return {502, std::string("youtube music: ") + sourceErrorStr(v.error()), json()};
            json items = json::array();
            for (const auto &sr : *v) {
                json it = json{{"ref", sr.sourceRef}, {"title", sr.rawTitle}, {"kind", "video"}};
                if (sr.overview)   it["artist"] = *sr.overview;
                if (sr.posterUrl)  it["poster"] = *sr.posterUrl;
                if (sr.runtimeMin) it["minutes"] = *sr.runtimeMin;
                items.push_back(std::move(it));
                if (static_cast<int>(items.size()) >= limit) break;
            }
            return {200, std::string(), json{{"items", items}, {"count", static_cast<int>(items.size())}, {"query", q}}};
        }
        auto r = ytmusic->search(q, {});
        if (!r) return {502, std::string("youtube music: ") + sourceErrorStr(r.error()), json()};
        json items = json::array();
        // Signed in (docs/24 «Личная музыка»), «моя музыка» — the empty query — is the account's own liked
        // songs: their list comes first, ahead of the home feed (the remote's pick falls back to the first hit).
        if (q.empty() && ytmusic->signedIn() && (kind.empty() || kind == "any" || kind == "playlist"))
            if (auto liked = ytmusic->tracks(ump::YouTubeMusicAdapter::kLikedRef); liked && !liked->empty()) {
                json it = json{{"ref", ump::YouTubeMusicAdapter::kLikedRef}, {"title", "Понравившиеся треки"},
                               {"kind", "playlist"}, {"playable", false}};
                if (!liked->front().artist.empty()) it["artist"] = liked->front().artist;
                if (!liked->front().thumb.empty()) it["poster"] = liked->front().thumb;
                items.push_back(std::move(it));
            }
        for (const auto &sr : *r) {
            const std::string k = sr.sourceRef.rfind("ytm_album_", 0) == 0 ? "album"
                                : sr.sourceRef.rfind("ytm_pl_", 0) == 0    ? "playlist"
                                                                           : "song";
            if (!kind.empty() && kind != "any" && kind != k) continue;
            json it = json{{"ref", sr.sourceRef}, {"title", sr.rawTitle}, {"kind", k}, {"playable", sr.isPlayable}};
            if (sr.overview)  it["artist"] = *sr.overview;
            if (sr.posterUrl) it["poster"] = *sr.posterUrl;
            items.push_back(std::move(it));
            if (static_cast<int>(items.size()) >= limit) break;
        }
        return {200, std::string(), json{{"items", items}, {"count", static_cast<int>(items.size())}, {"query", q}}};
    };
    auto ytmSearchAnswer = [&](const std::string &q, const std::string &kind, int limit) -> YtmSearchAnswer {
        const std::string key = kind + '\n' + std::to_string(limit) + '\n' + q;
        std::promise<YtmSearchAnswer> mine;
        std::shared_future<YtmSearchAnswer> answer;
        bool fetch = false;
        {
            std::lock_guard<std::mutex> lk(ytmSearchMu);
            const long long now = nowMs();
            for (auto it = ytmSearchKept.begin(); it != ytmSearchKept.end();)
                it = now - it->second.first >= kYtmSearchKeepMs ? ytmSearchKept.erase(it) : std::next(it);
            if (auto it = ytmSearchKept.find(key); it != ytmSearchKept.end()) {
                answer = it->second.second;
            } else {
                answer = mine.get_future().share();
                ytmSearchKept[key] = {now, answer};
                fetch = true;
            }
        }
        if (!fetch) return answer.get();
        YtmSearchAnswer a;
        try { a = ytmSearchFetch(q, kind, limit); } catch (...) { a = {502, "youtube music: search failed", json()}; }
        mine.set_value(a);
        if (a.status != 200) { std::lock_guard<std::mutex> lk(ytmSearchMu); ytmSearchKept.erase(key); }
        return a;
    };
    server.Get("/api/ytmusic/search", [&](const httplib::Request &req, httplib::Response &res) {
        if (!ytmusic->enabled()) { sendError(res, "youtube music source disabled", 503); return; }
        const std::string q    = req.has_param("q")    ? req.get_param_value("q")    : std::string();
        const std::string kind = req.has_param("kind") ? req.get_param_value("kind") : std::string();
        int limit = 20;
        try { if (req.has_param("limit")) limit = std::stoi(req.get_param_value("limit")); } catch (...) {}
        if (limit < 1) limit = 1;
        const YtmSearchAnswer a = ytmSearchAnswer(q, kind, limit);
        if (a.status != 200) { sendError(res, a.error, a.status); return; }
        sendJson(res, a.body);
    });

    // The voice «включи …» ahead of the TV (docs/24 «Музыка по голосу быстрее»). script.troy_muzyka queues
    // `music` {cmd, query} with POST /api/remote; the TV learns of it at its next poll (every 0.7 s), searches
    // (/api/ytmusic/search), opens its pick and asks /api/streams for track 1 — and only then did yt-dlp start.
    // All of that is known the moment the command arrives: run the same search (kept above, so the TV's
    // search is answered at once), make the pick RemoteRelay::searchMusic makes, and resolve its track 1
    // ahead (YtDlpResolver::warm). The TV's /api/streams then shares the run or finds the link cached. The
    // same YouTube requests as the TV's, only sooner; nothing extra unless the TV never comes (app closed).
    auto ytmWarmMusic = [&](json arg) {
        if (arg.is_string()) arg = json::parse(arg.get<std::string>(), nullptr, false);
        if (!arg.is_object() || !ytmusic->enabled()) return;
        const std::string cmd = arg.value("cmd", std::string());
        if (cmd != "play" && cmd != "likes" && cmd != "playlist" && cmd != "clip") return;
        std::string q = arg.contains("query") && arg["query"].is_string() ? arg["query"].get<std::string>() : std::string();
        const auto ws = [](unsigned char c) { return std::isspace(c) != 0; };
        while (!q.empty() && ws(q.back())) q.pop_back();
        q.erase(q.begin(), std::find_if(q.begin(), q.end(), [&](char c) { return !ws(static_cast<unsigned char>(c)); }));
        // as Main.qml's `music` branch asks: /api/ytmusic/search (kind "" / playlist, 20) or /api/ytmusic/clip (10)
        const std::string kind = cmd == "playlist" ? "playlist" : cmd == "clip" ? "clip" : "";
        const bool clip = kind == "clip";
        if (clip && q.empty()) return;
        std::thread([&, q, kind, clip] {
            const auto t0 = std::chrono::steady_clock::now();
            const auto ms = [&] { return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                            std::chrono::steady_clock::now() - t0).count()); };
            const YtmSearchAnswer a = ytmSearchAnswer(q, kind, clip ? 10 : 20);
            if (a.status != 200) { std::cout << "music warm-up: «" << q << "» search failed: " << a.error << std::endl; return; }
            // RemoteRelay::searchMusic: playlist wants a playlist/album, play/likes a song; else the first hit.
            // RemoteRelay::searchClip takes the first clip.
            const json items = a.body.value("items", json::array());
            const json *pick = nullptr;
            for (const auto &o : items) {
                if (clip) break;
                const std::string k = o.value("kind", std::string());
                if (kind == "playlist" ? (k == "playlist" || k == "album") : k == "song") { pick = &o; break; }
            }
            if (!pick && !items.empty()) pick = &items[0];
            const std::string ref = pick ? pick->value("ref", std::string()) : std::string();
            if (ref.empty()) { std::cout << "music warm-up: «" << q << "» found nothing" << std::endl; return; }
            auto offers = clip ? ytmusic->getOffers(ref, 0, 0)    // onClipResolved: a «film», s0e0
                               : ytmusic->getOffers(ref, 1, 1);   // Main.qml opens the pick at s1e1
            if (!offers || offers->empty()) {
                std::cout << "music warm-up: «" << q << "» -> " << ref << ": no track 1 ("
                          << (offers ? std::string("empty") : sourceErrorStr(offers.error())) << ")" << std::endl;
                return;
            }
            const std::string key = offers->front().streamRef;
            const std::string searched = ms();
            auto link = ytHomeResolver->warm(key);
            std::cout << "music warm-up: «" << q << "» -> " << ref << (clip ? " clip (" : " s1e1 (") << key << "): search " << searched
                      << " ms, link " << (link ? "ready" : std::string("not resolved: ") + sourceErrorStr(link.error()))
                      << " at " << ms() << " ms" << std::endl;
        }).detach();
    };

    // ---- a music video on YouTube (voice: «Трой, включи клип …», docs/24 «Клип») -------------------
    // The video player's counterpart of /api/ytmusic/search: InnerTube's «Videos» filter, official clips
    // first (YouTubeMusicAdapter::searchVideos). Items {ref: "ytv_<videoId>", title, artist, kind: "video",
    // poster, minutes}; the client opens the first one in the video player, and /api/streams?id=ytv_…
    // resolves the picture through yt-dlp — the same guard (cache, pause, hourly cap) as the songs.
    // Metadata only here: one InnerTube request, no yt-dlp.
    server.Get("/api/ytmusic/clip", [&](const httplib::Request &req, httplib::Response &res) {
        if (!ytmusic->enabled()) { sendError(res, "youtube music source disabled", 503); return; }
        const std::string q = req.has_param("q") ? req.get_param_value("q") : std::string();
        if (q.empty()) { sendError(res, "missing query param: q", 400); return; }
        int limit = 10;
        try { if (req.has_param("limit")) limit = std::stoi(req.get_param_value("limit")); } catch (...) {}
        if (limit < 1) limit = 1;
        const YtmSearchAnswer a = ytmSearchAnswer(q, "clip", limit);   // kept 10 min, shared with the warm-up
        if (a.status != 200) { sendError(res, a.error, a.status); return; }
        sendJson(res, a.body);
    });

    // ---- clips as a radio (the owner 19.10.2026: «после окончания клипа сам включается следующий похожий») --
    // GET /api/ytmusic/clip/next?v=<videoId|ytv_id>&seen=<id,id,…>[&warm=1] → the clip after v: the first of
    // v's clip radio (YouTubeMusicAdapter::clipRadio — official videos first) that is not in seen (the
    // chain played so far). {ref: "ytv_<id>", title, artist, poster, minutes, left}; 404 when nothing is
    // left. warm=1 (the player asks ~30 s before its clip ends): yt-dlp resolves the picked one now, so the
    // next clip starts the moment this one ends — one run per clip, the same one the TV would make anyway.
    server.Get("/api/ytmusic/clip/next", [&](const httplib::Request &req, httplib::Response &res) {
        if (!ytmusic->enabled()) { sendError(res, "youtube music source disabled", 503); return; }
        std::string v = req.has_param("v") ? req.get_param_value("v") : std::string();
        if (v.rfind("ytv_", 0) == 0) v = v.substr(4);
        if (v.empty()) { sendError(res, "missing query param: v", 400); return; }
        std::set<std::string> seen{v};
        if (req.has_param("seen")) {
            std::stringstream ss(req.get_param_value("seen"));
            for (std::string id; std::getline(ss, id, ',');) {
                if (id.rfind("ytv_", 0) == 0) id = id.substr(4);
                if (!id.empty()) seen.insert(id);
            }
        }
        auto radio = ytmusic->clipRadio(v);
        if (!radio) {
            sendError(res, std::string("youtube music: ") + sourceErrorStr(radio.error()),
                      radio.error() == ump::SourceError::NotFound ? 404 : 502);
            return;
        }
        const ump::YouTubeMusicAdapter::Track *pick = nullptr;
        int left = 0;
        for (const auto &t : *radio)
            if (!seen.count(t.videoId)) { if (!pick) pick = &t; ++left; }
        if (!pick) { sendError(res, "no more clips like this one", 404); return; }
        const std::string ref = "ytv_" + pick->videoId;
        json body{{"ok", true}, {"ref", ref}, {"title", pick->title}, {"left", left - 1}};
        if (!pick->artist.empty()) body["artist"] = pick->artist;
        if (!pick->thumb.empty()) body["poster"] = pick->thumb;
        if (pick->durationSec > 0) body["minutes"] = (pick->durationSec + 59) / 60;
        std::cout << "clip radio: after " << v << " -> " << pick->videoId << " «" << pick->title << "» ("
                  << radio->size() << " in the radio, " << seen.size() << " seen)" << std::endl;
        sendJson(res, body);
        if (req.has_param("warm") && req.get_param_value("warm") == "1")
            std::thread([&, ref, resolver = clientYtResolver(req)] {
                auto offers = ytmusic->getOffers(ref, 0, 0);
                if (!offers || offers->empty()) return;
                auto link = resolver->warm(offers->front().streamRef);
                std::cout << "clip radio: " << ref << " link " << (link ? "ready" : std::string("not resolved: ")
                          + sourceErrorStr(link.error())) << std::endl;
            }).detach();
    });

    // ---- YouTube: any video (docs/25-youtube.md, server/YouTube.h) ----------------------------------
    umpgw::registerYouTubeRoutes(server, *youtube, youtubeKept,
                                 [](httplib::Response &res, const json &j, int st) { sendJson(res, j, st); });

    // ---- the weather for a month: the TV's weather screen past Home Assistant's week (server/Weather.h) ----
    static umpgw::CurlHttpClient weatherHttp("C:/Windows/System32/curl.exe", {}, 20);
    static umpgw::WeatherMonth weatherMonth(weatherHttp);
    umpgw::registerWeatherRoutes(server, weatherMonth,
                                 [](httplib::Response &res, const json &j, int st) { sendJson(res, j, st); });

    // ---- synchronized lyrics (LRCLIB, server/Lyrics.h) ----------------------------------------------
    static umpgw::CurlHttpClient lyricsHttp("C:/Windows/System32/curl.exe", {}, 15);
    static umpgw::LyricsService lyricsSvc(lyricsHttp);
    umpgw::registerLyricsRoutes(server, lyricsSvc,
                                [](httplib::Response &res, const json &j, int st) { sendJson(res, j, st); });

    // ---- digital-stream song recognition (Shazam via tools/recognize_song.py, server/Recognize.h) ----
    const std::string recognizeScript = [] {
        if (const char *p = std::getenv("UMP_RECOGNIZE_SCRIPT"); p && *p) return std::string(p);
        for (const char *c : { "tools/recognize_song.py", "../tools/recognize_song.py",
                               "../../tools/recognize_song.py" }) {
            std::error_code ec;
            if (std::filesystem::exists(c, ec)) return std::filesystem::absolute(c, ec).string();
        }
        return std::string();
    }();
    const bool recognizeViaPrepare = recognizeScript.empty() && !prepareScript.empty();
    const std::string effectiveRecognizeScript = recognizeViaPrepare ? prepareScript : recognizeScript;
    umpgw::RecognizeService recognizeSvc(
        [&](const std::string &src, long long posMs, const std::string &ua,
            const std::string &referer, int audioTrack) -> umpgw::RecJson {
            if (effectiveRecognizeScript.empty() || pythonExe.empty()) {
                return {{"ok", false}, {"error", "Распознавание треков не настроено (запустите Enable-Preparation.cmd в папке шлюза)"}};
            }
            std::vector<std::string> args{effectiveRecognizeScript};
            if (recognizeViaPrepare) args.emplace_back("--recognize");
            args.emplace_back("--src"); args.emplace_back(src);
            args.emplace_back("--pos-ms"); args.emplace_back(std::to_string(posMs));
            args.emplace_back("--audio-track"); args.emplace_back(std::to_string(audioTrack));
            if (!ua.empty())      { args.emplace_back("--ua"); args.emplace_back(ua); }
            if (!referer.empty()) { args.emplace_back("--referer"); args.emplace_back(referer); }
            std::vector<std::string> env;
            if (!pythonPath.empty()) env.push_back("PYTHONPATH=" + pythonPath);
            std::string captured;
            const int rc = ump::runProcess(pythonExe, args, [&](const std::string &line) {
                captured += line;
                captured += '\n';
            }, /*lowPriority=*/false, env, /*stallMs=*/28000, /*utf8Args=*/true);
            if (rc == ump::kStalledExitCode)
                return {{"ok", false}, {"error", "Распознавание заняло слишком много времени"}};
            auto parsed = umpgw::parseRecognizeOutput(captured);
            if (parsed.is_object()) return parsed;
            return {{"ok", false}, {"error", "Не удалось разобрать ответ распознавателя (код " + std::to_string(rc) + ")"}};
        },
        localMediaDir,
        preparedDir,
        [&](const std::string &id, int s, int e) -> std::string {
            const std::string key = id + ":" + std::to_string(s) + ":" + std::to_string(e);
            if (std::string pf = prepared.readyFile(key); !pf.empty())
                return (std::filesystem::path(preparedDir) / pf).string();
            if (std::string cf = rawCache.doneFile(key); !cf.empty())
                return (std::filesystem::path(rawCacheDir) / cf).string();
            return {};
        },
        [&](const std::string &query) -> umpgw::MusicMatch {
            if (!ytmusic->enabled() || query.empty()) return {};
            const YtmSearchAnswer a = ytmSearchAnswer(query, "song", 5);
            if (a.status != 200 || !a.body.is_object() || !a.body.contains("items") || !a.body["items"].is_array())
                return {};
            for (const auto &it : a.body["items"]) {
                if (!it.is_object()) continue;
                const std::string ref = it.value("ref", std::string());
                if (ref.empty()) continue;
                std::string title = it.value("title", std::string());
                const std::string artist = it.value("artist", std::string());
                if (!artist.empty() && !title.empty()) title = artist + " — " + title;
                return {ref, title, it.value("poster", std::string())};
            }
            return {};
        });
    umpgw::registerRecognizeRoutes(server, recognizeSvc,
                                   [](httplib::Response &res, const json &j, int st) { sendJson(res, j, st); });
    std::cout << "Song recognition: "
              << (effectiveRecognizeScript.empty() || pythonExe.empty()
                      ? std::string("OFF (needs Enable-Preparation.cmd with PyAV + shazamio)")
                      : "ON via " + effectiveRecognizeScript + (recognizeViaPrepare ? " --recognize" : ""))
              << std::endl;

    // ---- raw catalog (for the thin client to pull over LAN) -----------------
    // The composed answer, remembered (perf 03.11.2026, G1): the same TV asks again on every start and
    // every return to the foreground, and composing it — the copy of the document, the age stamps, the
    // filters, the day's shelves, the dump, the ETag hash — cost ~14 ms of CPU each time, a 304 included
    // (the tag is the hash of the composed body). Everything the composition reads is in the key: the
    // snapshot (by identity), the host the posters point at, lean, the effective age cap, hide-watched,
    // the kids cap, the day's seed, the viewer's history ids (and finished films when hiding them), and
    // the revisions of the age ratings and the kids list. A new snapshot, a newly started title, the
    // next day or a new rating is simply another key.
    // Kept gzipped only (perf 03.11.2026, G8): every TV asks with Accept-Encoding gzip (Qt adds it), and the
    // plain 0.4–1.3 MB copy beside the gzip sat in memory for nobody; a client without gzip (curl, a test)
    // gets it inflated per request (~3 ms for the full document).
    struct CatalogAnswer {
        std::string gz;     // the body gzipped…
        std::string plain;  // …or, only when gzip failed, the body itself
        std::string tag;
    };
    struct CatalogMemoEntry {
        std::weak_ptr<const CatalogSnapshot> snap;   // weak: a replaced snapshot is not kept alive by this
        std::string key;
        std::shared_ptr<const CatalogAnswer> answer;
    };
    std::mutex catalogMemoMu;
    std::list<CatalogMemoEntry> catalogMemo;   // most recent first
    server.Get("/api/catalog", [&](const httplib::Request &req, httplib::Response &res) {
        if (umediaCatalogMode) {
            const auto snap = getSnap();
            if (snap->json.empty() && rebuilding.load()) {
                res.set_header("Retry-After", "1");
                sendError(res, "Каталог загружается", 503);
                return;
            }
            // Point proxied poster URLs at this gateway (the host the client used to reach us). One pass:
            // replacing in place shifted the 1.3 MB tail once per placeholder (CatalogWire.h).
            const std::string host = req.get_header_value("Host");
            const std::string imghost = host.empty() ? std::string() : ("http://" + host);
            // A TV that lists YouTube Music tracks on demand (APK 89+) asks for the lean document.
            const bool lean = req.has_param("lean") && req.get_param_value("lean") != "0";
            // Parental age-gate (#28 + #4): ?maxAge=N drops titles rated above N; the server-held cap
            // (UMP_PARENTAL_MAXAGE, unless unlocked) is a FLOOR the client can't exceed, so the kids limit
            // holds even with no ?maxAge. An unrated title (age "") is treated as 0 (allowed).
            // A kids profile is filtered by the kids list below, not by an age cap (KidsList.h).
            const auto kidsCap = kidsCapFor(req);
            const auto childProfile = kidsCap ? childIdFor(req) : std::string();
            int maxAge = std::numeric_limits<int>::max();
            if (req.has_param("maxAge")) { try { maxAge = std::stoi(req.get_param_value("maxAge")); } catch (...) {} }
            maxAge = std::min(maxAge, std::min(parentalCap(), kidsCap ? std::numeric_limits<int>::max()
                                                                      : profileCapFor(req)));   // #22: the profile binds the cap
            // #41 hide-watched: drop titles the (per-profile) viewer has finished. A finished MOVIE is one
            // with progress >= 0.95 at s0e0; series are left (a "watched" series is ambiguous per-episode).
            const bool hideWatched = req.has_param("hideWatched") && req.get_param_value("hideWatched") != "0";
            const std::string prof = req.has_param("profile") ? req.get_param_value("profile") : std::string();
            std::set<std::string> watchedMovies, touched;   // finished films; anything with a history entry
            for (const auto &p : progress.recent(1000, prof)) {
                touched.insert(p.id);
                if (p.s == 0 && p.e == 0 && p.progress >= 0.95) watchedMovies.insert(p.id);
            }
            // ?feedSeed=N pins the day's draw (for looking at tomorrow's feed, and for tests).
            uint64_t seed = umpgw::feedSeed(prof, nowMs());
            if (req.has_param("feedSeed")) { try { seed = std::stoull(req.get_param_value("feedSeed")); } catch (...) {} }

            std::string key = imghost;
            key += '\n'; key += prof;
            key += '\n'; key += lean ? 'L' : 'F'; key += hideWatched ? 'H' : 'A';
            key += '\n'; key += std::to_string(maxAge);
            key += '\n'; key += kidsCap ? std::to_string(*kidsCap) + "/" + std::to_string(kidsList.revision()) : std::string("-");
            key += '\n'; key += std::to_string(seed);
            key += '\n'; key += std::to_string(ageRatings.revision());
            if (kidsCap) key += "/"+std::to_string(kidsPlayback.revision());
            else {
                key += '/'; key += std::to_string(recMeta.revision());
                key += '/'; key += std::to_string(getSeriesPool()->rev);
                key += '/'; key += std::to_string(viewerLibrary.revision());
                key += '/'; key += std::to_string(progressFinished.revision());
                key += '/'; key += std::to_string(watchSessions.revision());
            }
            for (const auto &id : touched) { key += '\n'; key += id; }
            if (hideWatched) { key += "\n\x01"; for (const auto &id : watchedMovies) { key += '\n'; key += id; } }

            std::shared_ptr<const CatalogAnswer> answer;
            {
                std::lock_guard<std::mutex> lk(catalogMemoMu);
                for (auto it = catalogMemo.begin(); it != catalogMemo.end(); ++it)
                    if (it->key == key && it->snap.lock() == snap) {
                        answer = it->answer;
                        catalogMemo.splice(catalogMemo.begin(), catalogMemo, it);
                        break;
                    }
            }
            if (!answer) {
                // Composed from the tree parsed once per snapshot, the host put in after the dump — the same
                // text as parsing the document with the host already in it, without the parse. A host that
                // JSON would escape (or a snapshot that never parsed) takes that old road instead.
                const bool hostPlain = std::all_of(imghost.begin(), imghost.end(), [](unsigned char c) {
                    return c >= 0x20 && c < 0x7f && c != '"' && c != '\\';
                });
                const bool treeOk = snap->parsed.is_object() && snap->parsed.contains("titles") && snap->parsed["titles"].is_object();
                const bool fromTree = hostPlain && treeOk;
                const bool filtered = maxAge < std::numeric_limits<int>::max() || hideWatched || kidsCap;
                std::string body;
                json doc;
                if (fromTree && !filtered) {
                    // Nothing to filter (every TV profile without a cap): written straight from the tree, with
                    // the ages, the day's personalized shelves, any injected series_index recommendations, and
                    // the lean drop applied on the way (CatalogWire.h dumpCatalogView) — without copying the tree.
                    const json &tree = snap->parsed;
                    const auto built = buildFeedForViewer(tree.at("titles"), tree.value("homeRows", json::array()), prof, seed, maxAge, /*composeHome=*/true);
                    const std::set<std::string> drop = lean ? umpgw::ytmTrackListsToDrop(tree) : std::set<std::string>();
                    body = umpgw::dumpCatalogView(tree, built.feed.homeRows, drop, [&](const std::string &id, const json &t) -> int {
                        // TMDB's certificates fill the ages the sources left empty (AgeRatings.h), as below.
                        if (t.is_object() && umpgw::ageFromLabel(t.value("age", std::string())) < 0)
                            return ageRatings.ageOfId(id);
                        return -1;
                    }, built.extraTitles);
                    body = umpgw::replaceAllOnce(body, "__IMGHOST__", imghost);
                } else if (fromTree) {
                    doc = snap->parsed;
                } else {
                    body = umpgw::replaceAllOnce(snap->json, "__IMGHOST__", imghost);
                    doc = json::parse(body, nullptr, false);
                }
                // TMDB's certificates fill the ages the sources left empty (AgeRatings.h): the TV shows
                // them, and the caps below read them.
                if (doc.is_object() && doc.contains("titles") && doc["titles"].is_object())
                    for (auto &[id, t] : doc["titles"].items())
                        if (t.is_object() && umpgw::ageFromLabel(t.value("age", std::string())) < 0)
                            if (const int a = ageRatings.ageOfId(id); a >= 0) t["age"] = std::to_string(a) + "+";
                if ((maxAge < std::numeric_limits<int>::max() || hideWatched || kidsCap)
                    && doc.is_object() && doc.contains("titles") && doc["titles"].is_object()) {
                    std::set<std::string> blocked;
                    json kept = json::object();
                    for (auto &[id, t] : doc["titles"].items()) {
                        const bool tooOld = t.is_object() && parseAge(t.value("age", std::string())) > maxAge;
                        const bool seen = hideWatched && t.is_object() && t.value("type", std::string()) == "movie" && watchedMovies.count(id);
                        const bool ordinaryKids = kidsCap && umpgw::kidsVisible(kidsVerdictOf(*kidsCap,id,t));
                        const bool once = kidsCap && !ordinaryKids && kidsPlayback.visible(childProfile,id);
                        const bool notForKids = kidsCap && !ordinaryKids && !once;
                        if (once) t["oneViewing"]=true;
                        if (tooOld || seen || notForKids) blocked.insert(id);
                        else kept[id] = t;
                    }
                    doc["titles"] = kept;
                    // For a kids profile only the kept titles survive anywhere — a row item, the hero or an
                    // episode tree that is not a catalog title (a YouTube Music card) is not on the list either.
                    auto gone = [&](const std::string &id) { return blocked.count(id) > 0 || (kidsCap && !kept.contains(id)); };
                    for (const char *rowsKey : {"homeRows", "musicRows"})   // musicRows: the «Музыка» tab (YtMusicShelf.h)
                        if (doc.contains(rowsKey) && doc[rowsKey].is_array())
                            for (auto &row : doc[rowsKey])
                                if (row.is_object() && row.contains("items") && row["items"].is_array()) {
                                    json fi = json::array();
                                    for (auto &it : row["items"]) if (it.is_string() && !gone(it.get<std::string>())) fi.push_back(it);
                                    row["items"] = fi;
                                }
                    // Don't let a blocked title leak via the hero or the episode tree.
                    if (doc.contains("featuredId") && doc["featuredId"].is_string() && gone(doc["featuredId"].get<std::string>()))
                        doc["featuredId"] = std::string();
                    if (doc.contains("episodes") && doc["episodes"].is_object()) {
                        json ep = json::object();
                        for (auto &[k, v] : doc["episodes"].items()) if (!gone(k)) ep[k] = v;
                        doc["episodes"] = ep;
                    }
                }
                if (doc.is_object() && doc.contains("titles") && doc["titles"].is_object()) {
                    if (kidsCap) {
                        doc["homeRows"] = umpgw::composeHomeRows(doc["titles"], doc.value("homeRows", json::array()), touched, seed);
                    } else {
                        const auto built = buildFeedForViewer(doc["titles"], doc.value("homeRows", json::array()), prof, seed, maxAge, /*composeHome=*/true);
                        for (auto &[eid, et] : built.extraTitles.items()) {
                            if (!doc["titles"].contains(eid)) {
                                json card = et;
                                if (!fromTree && card.contains("poster") && card["poster"].is_string())
                                    card["poster"] = umpgw::replaceAllOnce(card["poster"].get<std::string>(), "__IMGHOST__", imghost);
                                doc["titles"][eid] = std::move(card);
                            }
                        }
                        doc["homeRows"] = built.feed.homeRows;
                    }
                    if (lean) umpgw::dropYtmTrackLists(doc);
                    body = doc.dump();
                    if (fromTree) body = umpgw::replaceAllOnce(body, "__IMGHOST__", imghost);
                }
                doc = json();
                auto made = std::make_shared<CatalogAnswer>();
                made->tag = umpgw::bodyEtag(body);
                if (!ump::gzipBody(body, made->gz)) { made->gz.clear(); made->plain = std::move(body); }
                answer = made;
                std::lock_guard<std::mutex> lk(catalogMemoMu);
                // Answers of a replaced snapshot can never match again: drop them with the oldest.
                catalogMemo.remove_if([&](const CatalogMemoEntry &e) { return e.snap.lock() != snap; });
                catalogMemo.push_front(CatalogMemoEntry{snap, std::move(key), answer});
                while (catalogMemo.size() > 6) catalogMemo.pop_back();
            }
            res.status = 200;
            applyCors(res);
            res.set_header("X-Catalog-Built-At", std::to_string(snap->builtAtMs));   // staleness signal (I9)
            // «This is the kids list, filtered for that cap.» A TV in kids mode accepts no catalog without
            // it: a gateway that does not know the profile (an older build, a deleted profile) would
            // otherwise hand a child the whole catalog without a word.
            if (kidsCap) res.set_header("X-UMP-Kids", std::to_string(*kidsCap));
            // The TV sends back the tag of the catalog it holds: unchanged -> 304 and nothing to download,
            // hash or parse. no-cache = "ask every time", which is what the TV does anyway.
            const std::string &tag = answer->tag;
            res.set_header("ETag", tag);
            res.set_header("Cache-Control", "no-cache");
            res.set_header("Vary", "Accept-Encoding");
            if (umpgw::etagMatches(req.get_header_value("If-None-Match"), tag)) { res.status = 304; return; }
            if (!answer->gz.empty() && umpgw::acceptsGzip(req.get_header_value("Accept-Encoding"))) {
                res.set_header("Content-Encoding", "gzip");
                // Straight out of the remembered answer (no copy into the response).
                std::shared_ptr<const CatalogAnswer> keep = answer;
                res.set_content_provider(keep->gz.size(), "application/json",
                                         [keep](size_t offset, size_t length, httplib::DataSink &sink) {
                                             return sink.write(keep->gz.data() + offset, length);
                                         });
            } else if (answer->gz.empty()) {
                res.set_content(answer->plain, "application/json");
            } else {
                std::string plain;
                if (!ump::gunzipBody(answer->gz, plain)) { sendError(res, "catalog unavailable", 500); return; }
                res.set_content(std::move(plain), "application/json");
            }
            return;
        }
        if (catalogPath.empty()) { sendError(res, "catalog not loaded", 503); return; }
        std::ifstream f(catalogPath, std::ios::binary);
        if (!f) { sendError(res, "catalog file unreadable", 503); return; }
        std::ostringstream ss;
        ss << f.rdbuf();
        res.status = 200;
        applyCors(res);
        res.set_content(ss.str(), "application/json");
    });

    // ---- library dashboard: counts, gaps, duplicates ------------------------
    // A health view over the live catalog + the local media folder. Cross-source duplicates and local
    // missing-episode gaps come from the pure core ops (findDuplicates / missingEpisodes).
    server.Get("/api/library/stats", [&](const httplib::Request &, httplib::Response &res) {
        json out;
        json bySource = json::object();
        json byType = json::object();
        int total = 0, missingPosters = 0, localUnmatched = 0;
        std::vector<ump::TitleRef> refs;
        if (umediaCatalogMode) {
            const auto sp = getSnap();
            const json &doc = sp->parsed;   // pre-parsed snapshot (I5)
            if (doc.is_object() && doc.contains("titles") && doc["titles"].is_object()) {
                for (const auto &[id, t] : doc["titles"].items()) {
                    if (!t.is_object()) continue;
                    ++total;
                    const std::string src = t.value("source", std::string());
                    const std::string typ = t.value("type", std::string());
                    if (!src.empty()) bySource[src] = bySource.value(src, 0) + 1;
                    if (!typ.empty()) byType[typ] = byType.value(typ, 0) + 1;
                    if (!t.contains("poster") || !t["poster"].is_string() || t["poster"].get<std::string>().empty())
                        ++missingPosters;
                    if (src == "local" && t.value("imdb", 0.0) <= 0.0) ++localUnmatched;
                    refs.push_back(ump::TitleRef{ id, t.value("title", std::string()),
                                                  t.value("year", 0), typ, src });
                }
            }
        }
        out["totals"] = json{{"titles", total}};
        out["byType"] = byType;
        out["bySource"] = bySource;
        out["missingPosters"] = missingPosters;
        out["localUnmatched"] = localUnmatched;

        // Cross-source duplicates (same title+year+type from >= 2 sources).
        json dups = json::array();
        for (const auto &g : ump::findDuplicates(refs))
            dups.push_back(json{{"key", g.key}, {"ids", g.ids}, {"sources", g.sources}});
        out["duplicates"] = dups;

        // Local missing episodes: re-scan the media folder, group, report per-season gaps.
        json gaps = json::array();
        if (!localMediaDir.empty()) {
            for (const auto &se : ump::groupLocalMedia(scanLocalRels(localMediaDir)).series) {
                auto sg = ump::missingEpisodes(se);
                if (sg.empty()) continue;
                json seasons = json::array();
                for (const auto &g : sg) seasons.push_back(json{{"season", g.season}, {"missing", g.missing}});
                gaps.push_back(json{{"series", se.title}, {"folder", se.folder}, {"seasons", seasons}});
            }
        }
        out["localMissingEpisodes"] = gaps;
        sendJson(res, out);
    });

    // Actionable maintenance report (#16): WHICH titles are broken, grouped by problem — so the owner
    // can fix what stats only counts. Reuses the pre-parsed snapshot + the same dup/gaps ops.
    server.Get("/api/library/needs-attention", [&](const httplib::Request &, httplib::Response &res) {
        json noPoster = json::array(), unmatched = json::array();
        std::vector<ump::TitleRef> refs;
        const int CAP = 200;
        if (umediaCatalogMode) {
            const auto sp = getSnap();
            const json &doc = sp->parsed;
            if (doc.is_object() && doc.contains("titles") && doc["titles"].is_object())
                for (const auto &[id, t] : doc["titles"].items()) {
                    if (!t.is_object()) continue;
                    const std::string src = t.value("source", std::string());
                    const std::string typ = t.value("type", std::string());
                    json row{{"id", id}, {"title", t.value("title", std::string())},
                             {"year", t.value("year", 0)}, {"source", src}};
                    if ((!t.contains("poster") || !t["poster"].is_string() || t["poster"].get<std::string>().empty())
                        && noPoster.size() < CAP) { row["reason"] = "no_poster"; noPoster.push_back(row); }
                    if (src == "local" && t.value("imdb", 0.0) <= 0.0 && unmatched.size() < CAP) {
                        row["reason"] = "unmatched"; unmatched.push_back(row);
                    }
                    refs.push_back(ump::TitleRef{ id, t.value("title", std::string()), t.value("year", 0), typ, src });
                }
        }
        json dups = json::array();
        for (const auto &g : ump::findDuplicates(refs)) dups.push_back(json{{"key", g.key}, {"ids", g.ids}, {"sources", g.sources}, {"reason", "duplicate"}});
        json gaps = json::array();
        if (!localMediaDir.empty())
            for (const auto &se : ump::groupLocalMedia(scanLocalRels(localMediaDir)).series) {
                auto sg = ump::missingEpisodes(se);
                if (sg.empty()) continue;
                json seasons = json::array();
                for (const auto &g : sg) seasons.push_back(json{{"season", g.season}, {"missing", g.missing}});
                gaps.push_back(json{{"series", se.title}, {"folder", se.folder}, {"seasons", seasons}, {"reason", "missing_episodes"}});
            }
        sendJson(res, json{{"noPoster", noPoster}, {"unmatched", unmatched}, {"duplicates", dups},
                           {"localMissingEpisodes", gaps},
                           {"counts", json{{"noPoster", noPoster.size()}, {"unmatched", unmatched.size()},
                                           {"duplicates", dups.size()}, {"localMissingEpisodes", gaps.size()}}}});
    });

    // On-demand local rescan (#46): re-walk the media folder and report what matched and what's missing
    // sidecar art / .nfo / subs — fast feedback after dropping in new files, WITHOUT a full snapshot
    // rebuild. With ?rebuild=1 it also kicks a background catalog rebuild (reusing the I9 guard) so the
    // freshly-scanned files actually enter the live catalog.
    server.Post("/api/library/scan", [&](const httplib::Request &req, httplib::Response &res) {
        if (localMediaDir.empty()) { sendError(res, "no local media folder configured", 400); return; }
        namespace fs = std::filesystem;
        const auto inventory = umpgw::scanMediaFiles(localMediaDir);
        const ump::LocalScan scan = ump::groupLocalMedia(inventory.paths);
        int episodes = 0, withNfo = 0, withPoster = 0, withSubs = 0, unmatched = 0;
        auto matched = [&](const std::string &title, int year) {
            return imdbData.lookup(title, std::string(), year).has_value();
        };
        for (const auto &mv : scan.movies) {
            const fs::path rel(mv.relpath);
            const std::string dirRel = rel.parent_path().generic_string();
            const std::string base = rel.stem().string();
            if (loadNfoMeta(localMediaDir, dirRel, base, /*series=*/false).any()) withNfo++;
            if (!findLocalPoster(localMediaDir, dirRel, base).empty()) withPoster++;
            if (!findSidecarSubs(localMediaDir, mv.relpath).empty()) withSubs++;
            if (!matched(mv.title, mv.year)) unmatched++;
        }
        for (const auto &se : scan.series) {
            episodes += static_cast<int>(se.episodes.size());
            if (loadNfoMeta(localMediaDir, se.folder, std::string(), /*series=*/true).any()) withNfo++;
            if (!findLocalPoster(localMediaDir, se.folder, std::string()).empty()) withPoster++;
            bool anySub = false;
            for (const auto &ep : se.episodes)
                if (!findSidecarSubs(localMediaDir, ep.relpath).empty()) { anySub = true; break; }
            if (anySub) withSubs++;
            if (!matched(se.title, se.year)) unmatched++;
        }
        bool kicked = false;
        const bool wantRebuild = req.has_param("rebuild") && req.get_param_value("rebuild") != "0";
        if (umediaCatalogMode && wantRebuild && inventory.error.empty()) {
            bool expected = false;
            if (rebuilding.compare_exchange_strong(expected, true)) {
                if (manualRebuildThread.joinable()) manualRebuildThread.join();
                setRebuild("running");
                manualRebuildThread = std::thread([&] {
                    try { auto fresh = buildSnap(); publishSnap(fresh); writeSnapCache(fresh); setRebuild("ok"); }
                    catch (const std::exception &ex) { setRebuild(std::string("failed: ") + ex.what()); }
                    catch (...) { setRebuild("failed: unknown"); }
                    rebuilding.store(false);
                });
                kicked = true;
            }
        }
        sendJson(res, json{
            {"movies", scan.movies.size()}, {"series", scan.series.size()}, {"episodes", episodes},
            {"withNfo", withNfo}, {"withPoster", withPoster}, {"withSubs", withSubs},
            {"unmatched", unmatched}, {"rebuildKicked", kicked}, {"complete", inventory.error.empty()}, {"error", inventory.error},
        });
    });

    // Poster image-cache report + prune (#40). The /api/img proxy keeps every poster it ever fetched as a
    // <hash>.img on disk and never evicts — over months that grows unbounded. GET reports total bytes;
    // POST evicts least-recently-used .img files until the cache fits under a byte budget (default
    // UMP_IMG_CACHE_MB, query ?maxMb overrides). Pure cache: deleting only forces a re-fetch on next view.
    auto imgCacheStat = [imgCacheDir]() {
        namespace fs = std::filesystem;
        long long bytes = 0; int files = 0;
        std::error_code ec;
        for (fs::directory_iterator it(imgCacheDir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec) continue;
            if (it->path().extension() != ".img") continue;   // skip *.img.tmp* in-flight writes
            const auto sz = it->file_size(fec);                // TOCTOU: file may vanish between listing+stat
            if (fec) continue;                                 // -> skip, don't fold uintmax_t(-1) into the total
            bytes += static_cast<long long>(sz);
            files++;
        }
        return std::pair<long long, int>{bytes, files};
    };
    server.Get("/api/library/cache", [&, imgCacheStat](const httplib::Request &, httplib::Response &res) {
        auto [bytes, files] = imgCacheStat();
        sendJson(res, json{{"bytes", bytes}, {"files", files}, {"dir", imgCacheDir}});
    });
    server.Post("/api/library/cache/prune", [&, imgCacheStat](const httplib::Request &req, httplib::Response &res) {
        namespace fs = std::filesystem;
        // Parse ?maxMb as a megabyte budget. Clamp to a sane ceiling BEFORE the *1MiB multiply so a huge
        // value can't overflow long long (which would wrap negative and silently fall through to the
        // default, the opposite of "give me a big budget"). 1<<40 MiB is an exabyte — far past any disk.
        long long maxBytes = -1;
        if (req.has_param("maxMb")) {
            try { long long mb = std::stoll(req.get_param_value("maxMb"));
                  if (mb >= 0 && mb <= (1LL << 40)) maxBytes = mb * 1024LL * 1024LL; }
            catch (...) {}
        }
        if (maxBytes < 0) {
            int mb = 256;
            if (const char *e = std::getenv("UMP_IMG_CACHE_MB")) { try { mb = std::stoi(e); } catch (...) {} }
            if (mb < 0) mb = 256;
            maxBytes = static_cast<long long>(mb) * 1024LL * 1024LL;
        }
        const bool dryRun = req.has_param("dryRun") && req.get_param_value("dryRun") != "0";
        struct Ent { fs::path p; long long size; long long mtime; };
        std::vector<Ent> ents; long long total = 0;
        std::error_code ec;
        for (fs::directory_iterator it(imgCacheDir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec || it->path().extension() != ".img") continue;
            const auto sz = it->file_size(fec); if (fec) continue;          // skip vanished/locked files
            const auto wt = it->last_write_time(fec); if (fec) continue;    // (don't poison totals with -1)
            ents.push_back(Ent{it->path(), static_cast<long long>(sz), static_cast<long long>(wt.time_since_epoch().count())});
            total += static_cast<long long>(sz);
        }
        // Evict oldest-first (LRU by mtime) until we're under budget.
        std::sort(ents.begin(), ents.end(), [](const Ent &a, const Ent &b) { return a.mtime < b.mtime; });
        long long freed = 0; int removed = 0; long long live = total;
        for (const auto &e : ents) {
            if (live <= maxBytes) break;
            if (!dryRun) { std::error_code rec; if (!fs::remove(e.p, rec)) continue; }
            freed += e.size; removed++; live -= e.size;
        }
        sendJson(res, json{{"before", total}, {"after", live}, {"freedBytes", freed},
                           {"removed", removed}, {"budget", maxBytes}, {"dryRun", dryRun}});
    });

    // Manual fix-match (#31): pin the correct IMDb tconst for a title the fuzzy matcher got wrong. The
    // override is stored by the title's STABLE ref (a local relpath / umedia sourceRef from the snapshot's
    // idToRef) so it survives the index-based catalog id shifting across rebuilds; titles without an
    // idToRef entry (local series) fall back to keying by the catalog id. Applied on the next rebuild.
    const std::string matchPath = (gwCacheRoot() / "match_override.json").string();
    std::mutex matchMutex;
    auto loadMatch = [matchPath]() -> json {
        std::ifstream f(matchPath, std::ios::binary);
        if (f) { json j = json::parse(f, nullptr, false); if (j.is_object()) return j; }
        return json::object();
    };
    server.Get("/api/library/match", [&](const httplib::Request &, httplib::Response &res) {
        std::lock_guard<std::mutex> lk(matchMutex);
        sendJson(res, loadMatch());
    });
    householdPost("/api/library/match", [&](const httplib::Request &req, httplib::Response &res) {
        json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("id") || !b["id"].is_string()) { sendError(res, "body must contain id", 400); return; }
        const std::string id = b["id"].get<std::string>();
        std::string tconst = b.value("tconst", std::string());
        const bool clear = b.value("remove", false) || tconst.empty();
        // Validate a tconst: "tt" + digits. Reject anything else so we never persist a junk identity.
        auto isTc = [](const std::string &s) {
            if (s.size() < 3 || s[0] != 't' || s[1] != 't') return false;
            for (size_t i = 2; i < s.size(); ++i) if (!std::isdigit((unsigned char)s[i])) return false;
            return true;
        };
        if (!clear && !isTc(tconst)) { sendError(res, "tconst must look like tt1234567", 400); return; }
        // Resolve the stable key: the snapshot's ref for this id when present, else the id itself.
        std::string key = id;
        { auto sp = getSnap(); if (sp) { auto it = sp->idToRef.find(id); if (it != sp->idToRef.end() && !it->second.empty()) key = it->second; } }
        std::lock_guard<std::mutex> lk(matchMutex);
        json m = loadMatch();
        if (clear) m.erase(key); else m[key] = tconst;
        // Atomic write doubles as the fix for a real race: buildUmediaCatalog reads this file WITHOUT
        // matchMutex (it is a free function declared above main, where the mutex lives), so a rebuild
        // running while this handler truncated the file read zero bytes, dropped every manual match,
        // and then baked that result into catalog_cache.json. With rename() the reader now sees either
        // the whole old file or the whole new one.
        if (!ump::writeFileAtomic(matchPath, m.dump())) {
            // Reporting ok:true on a failed write is worse than an error: the user sees the fix
            // accepted, rebuilds, and finds the same wrong match with nothing to explain it.
            std::cerr << "warning: could not write " << matchPath << std::endl;
            sendError(res, "не удалось сохранить привязку", 500);
            return;
        }
        sendJson(res, json{{"ok", true}, {"key", key}, {"tconst", clear ? std::string() : tconst},
                           {"cleared", clear}, {"hint", "rebuild the catalog to apply"}});
    });

    // A const REFERENCE into the immutable snapshot's already-parsed "titles" — no per-request deep copy
    // (the whole titles object was being copied on every /similar,/recommendations,/collections,/random,
    // /resume,/calendar). The caller passes a `keep` shared_ptr that holds the snapshot alive for the
    // reference's lifetime (the atomic swap can't free it underneath us). Empty object when not ready.
    static const json kEmptyTitles = json::object();
    auto liveTitles = [&](std::shared_ptr<const CatalogSnapshot> &keep) -> const json & {
        if (!umediaCatalogMode) return kEmptyTitles;
        keep = getSnap();
        if (keep->parsed.is_object() && keep->parsed.contains("titles") && keep->parsed["titles"].is_object())
            return keep->parsed["titles"];
        return kEmptyTitles;
    };

    // ---- upcoming-episodes calendar (#19): TMDB next_episode_to_air per series --------------------
    server.Get("/api/calendar", [&](const httplib::Request &, httplib::Response &res) {
        if (!tmdb->enabled()) { sendError(res, "TMDB not configured", 503); return; }
        std::shared_ptr<const CatalogSnapshot> liveKeep; const json &titles = liveTitles(liveKeep);
        int budget = 20;   // bounded TMDB calls (two per series)
        if (const char *b = std::getenv("UMP_CALENDAR_BUDGET")) { try { budget = std::stoi(b); } catch (...) {} }
        json out = json::array();
        for (const auto &[id, t] : titles.items()) {
            if (budget <= 0) break;
            if (!t.is_object() || t.value("type", std::string()) != "series") continue;
            const std::string title = t.value("title", std::string());
            if (title.empty()) continue;
            --budget;
            auto na = tmdb->nextAir(title, t.value("year", 0));
            if (!na || !na->any()) continue;
            out.push_back(json{{"id", id}, {"title", title}, {"airDate", na->airDate},
                               {"epName", na->name}, {"season", na->season}, {"episode", na->episode}});
        }
        // soonest first
        std::sort(out.begin(), out.end(), [](const json &a, const json &b) {
            return a.value("airDate", std::string()) < b.value("airDate", std::string());
        });
        sendJson(res, out);
    });

    // ---- collections / franchises (#18) -------------------------------------
    server.Get("/api/collections", [&](const httplib::Request &, httplib::Response &res) {
        auto sp = getSnap();   // #33: precomputed at snapshot-build time (see hydrateSnap)
        sendJson(res, (sp && sp->collections.is_array()) ? sp->collections : json::array());
    });

    // ---- "Surprise me": a random playable title (optionally filtered) --------
    server.Get("/api/random", [&](const httplib::Request &req, httplib::Response &res) {
        std::shared_ptr<const CatalogSnapshot> liveKeep; const json &titles = liveTitles(liveKeep);
        ump::TitleFilter filt;
        auto ip = [&](const char *k, int d) { try { return req.has_param(k) ? std::stoi(req.get_param_value(k)) : d; } catch (...) { return d; } };
        auto dp = [&](const char *k, double d) { try { return req.has_param(k) ? std::stod(req.get_param_value(k)) : d; } catch (...) { return d; } };
        filt.yearMin = ip("year_min", 0); filt.yearMax = ip("year_max", 0); filt.minRating = dp("min_rating", 0.0);
        filt.genre = req.has_param("genre") ? req.get_param_value("genre") : std::string();
        filt.source = req.has_param("source") ? req.get_param_value("source") : std::string();
        filt.type = req.has_param("type") ? req.get_param_value("type") : std::string();
        std::vector<std::string> pool;
        for (const auto &[id, t] : titles.items()) {
            if (!t.is_object() || !t.value("available", false)) continue;
            ump::Title tt;   // project the few fields the filter needs
            tt.year = t.value("year", 0); tt.imdb = t.value("imdb", 0.0);
            tt.type = t.value("type", std::string()); tt.source = t.value("source", std::string());
            if (t.contains("genres") && t["genres"].is_array())
                for (const auto &g : t["genres"]) if (g.is_string()) tt.genres.push_back(g.get<std::string>());
            if (filt.matches(tt)) pool.push_back(id);
        }
        if (pool.empty()) { sendError(res, "no matching title", 404); return; }
        // thread_local: httplib dispatches handlers on a thread pool, so a shared engine would be a
        // data race. unsigned long long (not size_t) is a standard-required distribution IntType.
        thread_local std::mt19937 rng(std::random_device{}());
        const auto idx = std::uniform_int_distribution<unsigned long long>(0, pool.size() - 1)(rng);
        sendJson(res, titles[pool[static_cast<size_t>(idx)]]);
    });

    // ---- cross-device "continue watching": centralized progress + title meta --
    // New endpoint (the legacy /api/continue keeps its ContinueItem shape for the existing client). This
    // joins the gateway's central watch history with live title metadata so ANY device — TV, phone web
    // remote — can render a ready "продолжить просмотр" row.
    server.Get("/api/resume", [&](const httplib::Request &req, httplib::Response &res) {
        std::shared_ptr<const CatalogSnapshot> liveKeep; const json &titles = liveTitles(liveKeep);
        const std::string profile = req.has_param("profile") ? req.get_param_value("profile") : std::string();
        json out = json::array();
        for (const auto &p : recentProgress(24, profile)) {   // most recently WATCHED first (ProgressSync.h)
            if (p.progress >= 0.95) continue;            // effectively finished → not "continue"
            json row{{"id", p.id}, {"s", p.s}, {"e", p.e}, {"progress", p.progress},
                     {"positionMs", p.positionMs}, {"durationMs", p.durationMs}};
            if (titles.contains(p.id) && titles[p.id].is_object()) {
                const json &t = titles[p.id];
                row["title"] = t.value("title", std::string());
                row["type"] = t.value("type", std::string());
                row["year"] = t.value("year", 0);
                if (t.contains("poster")) row["poster"] = t["poster"];
            }
            out.push_back(row);
        }
        sendJson(res, out);
    });

    // ---- Personalized recommendations: «Для вас» + «Потому что вы смотрели X» (Recommendations.h) -----
    // Shares the exact composition with /api/catalog so zero cards duplicate across recRows and HomeFeed,
    // off-catalog watched titles (series_index, WatchSessions, CDN films) resolve as real seeds,
    // RU/EN genres unify via IDF cosine, TMDB collaborative graph & keywords fuse when cached,
    // dismissed cards («Не предлагать») are excluded & teach negative affinity, and playable series_index
    // discoveries are pre-injected into /api/catalog's titles map.
    server.Get("/api/recommendations", [&](const httplib::Request &req, httplib::Response &res) {
        std::shared_ptr<const CatalogSnapshot> liveKeep; const json &titles = liveTitles(liveKeep);
        if (titles.empty()) { sendJson(res, json::array()); return; }
        const std::string profile = req.has_param("profile") ? req.get_param_value("profile") : std::string();
        uint64_t seed = umpgw::feedSeed(profile, nowMs());
        if (req.has_param("feedSeed")) { try { seed = std::stoull(req.get_param_value("feedSeed")); } catch (...) {} }
        int maxAge = std::min(parentalCap(), profileCapFor(req));
        if (req.has_param("maxAge")) { try { maxAge = std::min(maxAge, std::stoi(req.get_param_value("maxAge"))); } catch (...) {} }
        const json staticRows = (liveKeep && liveKeep->parsed.is_object())
                              ? liveKeep->parsed.value("homeRows", json::array()) : json::array();
        const auto built = buildFeedForViewer(titles, staticRows, profile, seed, maxAge, /*composeHome=*/false);
        sendJson(res, built.feed.recRows);
    });

    // ---- "Похожее": hybrid content + TMDB similar titles for a single title (I13) ----
    // Works WITHOUT watch history (powers the title page's "Похожее" row). Resolves seeds from both the
    // snapshot catalog and series_index. Optional ?profile= excludes already watched/dismissed items.
    server.Get("/api/similar", [&](const httplib::Request &req, httplib::Response &res) {
        if (!req.has_param("id")) { sendError(res, "missing query param: id", 400); return; }
        const std::string seedId = req.get_param_value("id");
        std::shared_ptr<const CatalogSnapshot> liveKeep; const json &titles = liveTitles(liveKeep);
        const auto pool = getSeriesPool();
        const auto metaSnap = recMeta.snapshot();
        umpgw::RecItem seedItem;
        bool found = false;
        if (titles.contains(seedId) && titles[seedId].is_object()) {
            seedItem = umpgw::recItemFromCatalogJson(seedId, titles[seedId], metaSnap.get());
            found = true;
        } else {
            const std::string ck = umpgw::recCatIdKey(seedId);
            if (!ck.empty()) {
                if (auto it = pool->allByCatKey.find(ck); it != pool->allByCatKey.end()) {
                    seedItem = it->second;
                    seedItem.id = seedId;
                    found = true;
                }
            }
        }
        if (!found) { sendError(res, "title not found", 404); return; }
        std::set<std::string> exclIds, exclTcs, exclCats;
        if (req.has_param("profile")) {
            const auto st = collectViewerState(req.get_param_value("profile"), titles, *pool, metaSnap.get());
            exclIds = st.excludeIds; exclTcs = st.excludeTconsts; exclCats = st.excludeCatKeys;
        }
        const json items = umpgw::rankSimilarTitles(seedItem, titles, metaSnap.get(), exclIds, exclTcs, exclCats, 16);
        sendJson(res, json{{"seedId", seedId}, {"items", items}});
    });

    // ---- live-TV channels (I14): Xtream get_live_streams + an optional M3U playlist (UMP_M3U_URL) ----
    // Returned as a flat channels[] (each with a directly-playable URL), NOT as IMDb catalog titles —
    // live TV has no tconst and never enters the canonical merge. Cached ~5 min so we don't refetch per poll.
    {
        auto chanMutex = std::make_shared<std::mutex>();
        auto chanCache = std::make_shared<json>(json::array());
        auto chanAt = std::make_shared<long long>(0);
        server.Get("/api/channels", [&, chanMutex, chanCache, chanAt](const httplib::Request &, httplib::Response &res) {
            {
                std::lock_guard<std::mutex> lk(*chanMutex);
                if (*chanAt > 0 && nowMs() - *chanAt < 5 * 60 * 1000) { sendJson(res, *chanCache); return; }
            }
            json out = json::array();
            if (xtream->enabled())
                if (auto chs = xtream->listChannels(300))
                    for (const auto &c : *chs)
                        out.push_back(json{{"name", c.name}, {"url", c.url}, {"logo", c.logo},
                                           {"group", c.group}, {"source", "xtream"}});
            if (const char *m3u = std::getenv("UMP_M3U_URL"); m3u && *m3u) {
                if (auto r = httpClient.get(m3u, {{"User-Agent", "Mozilla/5.0"}}); r && r->status >= 200 && r->status < 300)
                    for (const auto &e : ump::parseM3u(r->body))
                        out.push_back(json{{"name", e.name}, {"url", e.url}, {"logo", e.logo},
                                           {"group", e.group}, {"source", "m3u"}});
            }
            json resp = json{{"channels", out}, {"count", out.size()}};
            {
                std::lock_guard<std::mutex> lk(*chanMutex);
                *chanCache = resp; *chanAt = nowMs();
            }
            sendJson(res, resp);
        });
    }

    // ---- NFO writer: backfill .nfo sidecars for matched local files ----------
    // POST /api/library/write-nfo  -> writes <basename>.nfo (movie) / tvshow.nfo (series) with title,
    // year and the resolved IMDb id, ONLY where no .nfo already exists (never clobbers the user's files).
    server.Post("/api/library/write-nfo", [&](const httplib::Request &, httplib::Response &res) {
        if (localMediaDir.empty()) { sendError(res, "no local media folder configured", 400); return; }
        namespace fs = std::filesystem;
        const ump::LocalScan scan = ump::groupLocalMedia(scanLocalRels(localMediaDir));
        json written = json::array(), skipped = json::array();
        auto tconstFor = [&](const std::string &title, int year) -> std::string {
            if (auto r = imdbData.lookup(title, std::string(), year)) return r->tconst;
            return std::string();
        };
        auto writeIfAbsent = [&](const fs::path &nfoPath, const std::string &xml, const std::string &label) {
            std::error_code ec;
            if (fs::exists(nfoPath, ec)) { skipped.push_back(label); return; }
            std::ofstream f(nfoPath, std::ios::binary);
            if (f) { f << xml; written.push_back(label); }
            else skipped.push_back(label);
        };
        for (const auto &mv : scan.movies) {
            const fs::path rel(mv.relpath);
            const fs::path dir = fs::path(localMediaDir) / rel.parent_path();
            // loadNfoMeta honors <basename>.nfo OR movie.nfo — if EITHER exists, don't write a second
            // (a fresh <basename>.nfo would silently shadow the user's movie.nfo).
            std::error_code ec;
            if (fs::exists(dir / "movie.nfo", ec)) { skipped.push_back(mv.relpath); continue; }
            const fs::path nfo = dir / (rel.stem().string() + ".nfo");
            writeIfAbsent(nfo, buildNfoXml(mv.title, mv.year, {}, "", tconstFor(mv.title, mv.year), false), mv.relpath);
        }
        for (const auto &se : scan.series) {
            const fs::path nfo = fs::path(localMediaDir) / se.folder / "tvshow.nfo";
            writeIfAbsent(nfo, buildNfoXml(se.title, se.year, {}, "", tconstFor(se.title, se.year), true),
                          se.folder.empty() ? se.title : se.folder);
        }
        sendJson(res, json{{"written", written}, {"skipped", skipped}});
    });

    // ---- OpenSubtitles (legal API) ------------------------------------------
    // GET /api/subtitles?imdb=tt..&lang=en,ru  -> [{language,fileId,release}]
    // GET /api/subtitles/link?file_id=N        -> {"link":"https://…"}  (a downloadable .srt URL)
    server.Get("/api/subtitles", [&](const httplib::Request &req, httplib::Response &res) {
        if (!opensubs.enabled()) { sendError(res, "OpenSubtitles not configured", 503); return; }
        if (!req.has_param("imdb")) { sendError(res, "missing query param: imdb", 400); return; }
        const std::string lang = req.has_param("lang") ? req.get_param_value("lang") : std::string("en");
        auto subs = opensubs.search(req.get_param_value("imdb"), lang);
        if (!subs) { sendError(res, "subtitle search failed", 502); return; }
        json out = json::array();
        for (const auto &s : *subs) out.push_back(json{{"language", s.language}, {"fileId", s.fileId}, {"release", s.release}});
        sendJson(res, out);
    });
    server.Get("/api/subtitles/link", [&](const httplib::Request &req, httplib::Response &res) {
        if (!opensubs.enabled()) { sendError(res, "OpenSubtitles not configured", 503); return; }
        if (!req.has_param("file_id")) { sendError(res, "missing query param: file_id", 400); return; }
        auto link = opensubs.downloadLink(req.get_param_value("file_id"));
        if (!link) { sendError(res, "could not resolve subtitle link", 502); return; }
        sendJson(res, json{{"link", *link}});
    });

    // ---- Trakt.tv sync (legal API) ------------------------------------------
    // POST /api/trakt/scrobble {imdb, progress, action:start|pause|stop}; GET /api/trakt/watchlist
    server.Post("/api/trakt/scrobble", [&](const httplib::Request &req, httplib::Response &res) {
        if (!trakt.enabled()) { sendError(res, "Trakt not configured", 503); return; }
        json b = json::parse(req.body, nullptr, false);
        if (b.is_discarded() || !b.is_object() || !b.contains("imdb")) { sendError(res, "body must contain imdb", 400); return; }
        const std::string imdb = b.value("imdb", std::string());
        const double prog = b.value("progress", 0.0);
        const std::string action = b.value("action", std::string("stop"));
        auto r = trakt.scrobble(imdb, prog, action);
        if (!r) { sendError(res, "scrobble failed", 502); return; }
        sendJson(res, json{{"ok", *r}});
    });
    server.Get("/api/trakt/watchlist", [&](const httplib::Request &, httplib::Response &res) {
        if (!trakt.enabled()) { sendError(res, "Trakt not configured", 503); return; }
        auto wl = trakt.watchlistMovies();
        if (!wl) { sendError(res, "watchlist fetch failed", 502); return; }
        json out = json::array();
        for (const auto &w : *wl) out.push_back(json{{"imdb", w.imdbId}, {"title", w.title}, {"year", w.year}});
        sendJson(res, out);
    });

    // ---- watchlist (#22): cross-device list + export/import ------------------
    // A single list is capped so a hostile/buggy import can't make the file (and each subsequent dedup)
    // grow without bound; writes are only accepted for the default ("") list or a REGISTERED profile, so
    // arbitrary ?profile= values can't accrete persisted keys (reads never materialize a key — wlPeek).
    auto wlProfile = [](const httplib::Request &req) { return req.get_param_value("profile"); };
    auto getWatchlist = [&](const httplib::Request &req, httplib::Response &res) {
        sendJson(res, viewerLibrary.ids(wlProfile(req)));
    };
    server.Get("/api/watchlist", getWatchlist);
    server.Get("/api/watchlist/export", [&, getWatchlist](const httplib::Request &req, httplib::Response &res) {
        res.set_header("Content-Disposition", "attachment; filename=\"umediaplus_watchlist.json\"");
        getWatchlist(req, res);
    });
    auto legacyWatchlist = [&](const httplib::Request &req, httplib::Response &res) {
        const auto profile = wlProfile(req);
        if (!profileExists(profile)) { sendError(res, "unknown profile", 404); return; }
        const json b = json::parse(req.body, nullptr, false);
        json ops = json::array();
        if (req.path == "/api/watchlist/import" && b.is_array()) {
            for (const auto &id : b) {
                if (id.is_string() && !id.get_ref<const std::string &>().empty())
                    ops.push_back({{"kind","watch"},{"id",id},{"on",true}});
                if (ops.size() >= 5000) break;
            }
        } else if (req.path == "/api/watchlist" && b.is_object() && b.contains("id") && b["id"].is_string()) {
            ops.push_back({{"kind","watch"},{"id",b["id"]},{"on",!b.value("remove", false)}});
        } else { sendError(res, "invalid watchlist", 400); return; }
        auto [status, result] = viewerLibrary.update(profile, {}, ops, true);
        if (status != 200) { sendJson(res, result, status); return; }
        sendJson(res, json{{"ok",true},{"count",result["ids"].size()}});
    };
    householdPost("/api/watchlist", legacyWatchlist);
    householdPost("/api/watchlist/import", legacyWatchlist);
    auto syncViewerLibrary = [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "invalid library request", 400); return; }
        const bool kid = req.path == "/api/kids/library";
        const std::string name = umpgw::kidsPercentDecode(req.get_header_value("X-UMP-Profile"));
        std::string profile;
        // Hold the registry while committing: deleting/recreating the same profile
        // cannot race an already validated write into the new viewer's library.
        std::lock_guard lock(profilesMutex);
        for (const auto &p : profiles) {
            if (p.value("id",std::string()) != name && p.value("name",std::string()) != name) continue;
            if (p.value("isKids",false) != kid) { sendError(res, "profile mismatch", 403); return; }
            profile = p.value("id",std::string()); break;
        }
        if (profile.empty() && (kid || (!name.empty() && name != "Зритель"))) {
            sendError(res, "unknown viewer", 404); return;
        }
        try {
            auto [status, result] = viewerLibrary.update(profile, b.value("device",std::string()), b.value("ops",json::array()), false,
                                                       viewerProfiles.cutoffLocked(profile));
            if (status == 200 && b.contains("ops") && b["ops"].is_array() && !b["ops"].empty()) recMeta.wake();
            sendJson(res, result, status);
        } catch (const json::exception &) { sendError(res, "invalid library change", 400); }
    };
    householdPost("/api/viewer/library", syncViewerLibrary);
    householdPost("/api/kids/library", syncViewerLibrary);

    // ---- profile registry (#12): manage viewer profiles shared across devices ----------------------
    server.Get("/api/profiles", [&](const httplib::Request &, httplib::Response &res) {
        sendJson(res, viewerProfiles.list());
    });
    // Create (no id) or update (matching id). Body: {id?, name, avatarColor?, isKids?, maxAge?, pin?, limits?,
    // voiceAdults?, currentPin (an existing PIN profile)}.
    // A "pin" is hashed into pinHash (salted per id) and never stored or echoed in clear.
    householdPost("/api/profiles", [&](const httplib::Request &req, httplib::Response &res) {
        try {
            const auto result = viewerProfiles.upsert(json::parse(req.body,nullptr,false),
                [&](const std::string &id, const json &previous, const std::string &pin) {
                    return pinTry("profile:" + id, pinHashOf(previous), fnv1aHex(id + ":" + pin));
                }, fnv1aHex);
            if (result.pinResult) { pinRefuse(result.pinResult, res); return; }
            sendJson(res, result.body, result.status);
        } catch (const json::exception &) {
            sendError(res,"invalid profile",400);
        }
    });
    // Deleting a PIN-protected profile takes its PIN too: a deleted kids profile is no kids profile, and the
    // TV that still names it would get the whole catalog.
    auto purgeViewer = [&](const std::string &viewer, int &removed) {
        return viewingHistory.eraseProfile(viewer,removed) && viewerLibrary.eraseProfile(viewer)
            && kidsTime.eraseProfile(viewer) && kidsAsks.eraseProfile(viewer) && kidsPlayback.eraseProfile(viewer);
    };
    {
        std::lock_guard lock(profilesMutex);
        std::vector<std::string> pending;
        for (const auto &p : profiles) if (p.value("removing",false)) pending.push_back(p.value("id",std::string()));
        for (const auto &id : pending) {
            int removed = 0;
            viewerProfiles.eraseLocked(id,nowMs(),[&](const std::string &viewer){return purgeViewer(viewer,removed);});
        }
    }
    auto deleteProfile = [&](const std::string &id, const std::string &pin, httplib::Response &res) {
        if (id.empty()) { sendError(res,"missing id",400); return; }
        std::lock_guard lock(profilesMutex);
        auto it=std::find_if(profiles.begin(),profiles.end(),[&](const json &p){return p.value("id",std::string())==id;});
        if (it==profiles.end()) { sendError(res,"profile not found",404); return; }
        if (const int r=pinTry("profile:"+id,pinHashOf(*it),fnv1aHex(id+":"+pin)); r) { pinRefuse(r,res); return; }
        int removed=0;
        if (!viewerProfiles.eraseLocked(id,nowMs(),[&](const std::string &v){return purgeViewer(v,removed);})) {
            sendError(res,"Удаление профиля ожидает записи на диск",503); return;
        }
        sendJson(res,{{"ok",true},{"id",id},{"progressRemoved",removed}});
    };
    householdDelete("/api/profiles", [&, deleteProfile](const httplib::Request &req, httplib::Response &res) {
        deleteProfile(req.has_param("id") ? req.get_param_value("id") : std::string(),
                      req.has_param("pin") ? req.get_param_value("pin") : std::string(), res);
    });
    householdPost("/api/profiles/delete", [&, deleteProfile](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        deleteProfile((b.is_object() && b.contains("id")) ? b.value("id", std::string()) : std::string(),
                      b.is_object() ? b.value("pin", std::string()) : std::string(), res);
    });
    // PIN-gated switch (#48): a pinless profile switches freely; one with a pinHash needs a server-validated
    // match. The client commits the switch only on {ok:true}, so the PIN is never trusted client-side.
    householdPost("/api/profiles/verify", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("id")) { sendError(res, "body must contain id", 400); return; }
        const std::string id = b.value("id", std::string()), pin = b.value("pin", std::string());
        std::lock_guard<std::mutex> lk(profilesMutex);
        for (const auto &p : profiles)
            if (p.is_object() && p.value("id", std::string()) == id) {
                const std::string have = pinHashOf(p);
                const int r = pinTry("profile:" + id, have, fnv1aHex(id + ":" + pin));
                if (r > 0) { sendJson(res, json{{"ok", false}, {"requiresPin", true}, {"retryAfterSec", r}}, 429); return; }
                sendJson(res, json{{"ok", r == 0}, {"requiresPin", !have.empty()}});
                return;
            }
        sendError(res, "profile not found", 404);
    });

    // ---- kids list (server/KidsList.h): what a kids profile sees, and the grown-ups' decisions ----------
    // The profile a kids-list request is about: ?profile= (id or name) when it names a kids profile, else
    // the first kids profile. Null when there is none. Caller holds profilesMutex.
    auto kidsProfileLocked = [&](const std::string &want) -> const json * {
        const json *first = nullptr;
        for (const auto &p : profiles) {
            if (!p.is_object() || !p.value("isKids", false)) continue;
            if (!want.empty() && (p.value("id", std::string()) == want || p.value("name", std::string()) == want)) return &p;
            if (!first) first = &p;
        }
        return want.empty() ? first : nullptr;
    };
    // The curation screen: every candidate (a children's genre) and every title a grown-up decided about,
    // with its verdict and rating. GET /api/kids[?profile=][&all=1]. Read-only, so no PIN. all=1 adds every other
    // title of the catalog (verdict "hidden", genre false) — what a grown-up may allow by hand, a documentary
    // without «Family» say — but no music: the kids' songs are a list of their own (server/KidsMedia.h).
    server.Get("/api/kids", [&](const httplib::Request &req, httplib::Response &res) {
        const bool all = req.has_param("all") && req.get_param_value("all") == "1";
        json prof = nullptr;
        int cap = 0;
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            if (const json *p = kidsProfileLocked(req.has_param("profile") ? req.get_param_value("profile") : std::string())) {
                prof = publicProfile(*p);
                if (p->contains("maxAge") && (*p)["maxAge"].is_number_integer() && (*p)["maxAge"].get<int>() >= 0) cap = (*p)["maxAge"].get<int>();
            }
        }
        const std::string host = req.get_header_value("Host");
        const std::string imghost = host.empty() ? std::string() : ("http://" + host);
        json items = json::array();
        std::map<std::string,long long> pendingAsks;
        if (prof.is_object()) {
            for (const auto &ask : kidsAsks.list(prof.value("id",std::string()),nowMs(),0,200))
                if (ask.value("state",std::string())=="open")
                    pendingAsks[ask.value("title",std::string())]=ask.value("at",0LL);
        }
        json counts{{"allow", 0}, {"auto", 0}, {"pending", 0}, {"deny", 0}, {"hidden", 0}};
        const auto sp = getSnap();
        if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object())
            for (const auto &[id, t] : sp->parsed["titles"].items()) {
                if (!t.is_object()) continue;
                const bool genre = umpgw::kidsGenre(t.value("genres", json()));
                const umpgw::KidsVerdict v = kidsVerdictOf(cap, id, t);
                const bool decided = v == umpgw::KidsVerdict::Allow || v == umpgw::KidsVerdict::Deny;
                if (!genre && !decided) {           // not a candidate: only when all of them are asked for
                    if (!all || umpgw::isAudioSource(t.value("source", std::string())) || id.rfind("ytm_", 0) == 0) continue;
                }
                const char *name = umpgw::kidsVerdictName(v);
                counts[name] = counts[name].get<int>() + 1;
                std::string poster = t.value("poster", std::string());
                if (const size_t h = poster.find("__IMGHOST__"); h != std::string::npos) poster.replace(h, 11, imghost);
                json it{{"id", id}, {"title", t.value("title", std::string())}, {"year", t.value("year", 0)},
                        {"type", t.value("type", std::string())}, {"poster", poster}, {"verdict", name},
                        {"age", ageOfTitle(id, t)}, {"genre", genre}, {"available", t.value("available", false)}};
                if (auto ask=pendingAsks.find(id); ask!=pendingAsks.end()) it["requestedMs"]=ask->second;
                if (it.value("age",-1)>=0) it["ageSource"]=umpgw::ageFromLabel(t.value("age",std::string()))>=0 ? "каталог" : "TMDB";
                if (const json r = ageRatings.ratingOfId(id); r.is_object()) { it["ageCountry"] = r["country"]; it["ageCert"] = r["cert"]; }
                items.push_back(std::move(it));
            }
        sendJson(res, json{{"profile", prof}, {"cap", cap}, {"counts", counts}, {"items", items},
                           {"decisions", kidsList.size()}});
    });
    // One title's verdict for the child: GET /api/kids/verdict?id=[&profile=] → {id, verdict, age, genre}. The grown-ups'
    // title page draws «Разрешить детям» / «Можно детям» from it (the plan's mockup 8). Read-only, so no PIN.
    server.Get("/api/kids/verdict", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string id = req.has_param("id") ? req.get_param_value("id") : std::string();
        if (id.empty()) { sendError(res, "missing id", 400); return; }
        int cap = 0;
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            const json *p = kidsProfileLocked(req.has_param("profile") ? req.get_param_value("profile") : std::string());
            if (!p) { sendError(res, "no kids profile", 404); return; }
            if (p->contains("maxAge") && (*p)["maxAge"].is_number_integer() && (*p)["maxAge"].get<int>() >= 0) cap = (*p)["maxAge"].get<int>();
        }
        json t;
        {
            const auto sp = getSnap();
            if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
                const auto &ts = sp->parsed["titles"];
                if (auto it = ts.find(id); it != ts.end()) t = *it;
            }
        }
        if (!t.is_object()) { sendError(res, "title not found", 404); return; }
        sendJson(res, json{{"id", id}, {"verdict", umpgw::kidsVerdictName(kidsVerdictOf(cap, id, t))},
                           {"age", ageOfTitle(id, t)}, {"genre", umpgw::kidsGenre(t.value("genres", json()))}});
    });
    // A grown-up's decision: POST /api/kids/decide {id, decision: "allow"|"deny"|"clear", pin, profile?}.
    // Takes the kids profile's PIN (when it has one) — the list is what keeps a child out of the rest.
    householdPost("/api/kids/decide", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || b.value("id", std::string()).empty()) { sendError(res, "body must contain id", 400); return; }
        const std::string id = b.value("id", std::string()), what = b.value("decision", std::string());
        const int d = what == "allow" ? 1 : what == "deny" ? -1 : what == "clear" ? 0 : 2;
        if (d == 2) { sendError(res, "decision must be allow, deny or clear", 400); return; }
        int cap = 0;
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            const json *p = kidsProfileLocked(b.value("profile", std::string()));
            if (!p) { sendError(res, "no kids profile", 404); return; }
            const std::string pid = p->value("id", std::string());
            if (const int r = pinTry("profile:" + pid, pinHashOf(*p), fnv1aHex(pid + ":" + b.value("pin", std::string()))); r != 0) {
                pinRefuse(r, res); return;
            }
            if (p->contains("maxAge") && (*p)["maxAge"].is_number_integer() && (*p)["maxAge"].get<int>() >= 0) cap = (*p)["maxAge"].get<int>();
        }
        json t;
        {
            const auto sp = getSnap();
            if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
                const auto &ts = sp->parsed["titles"];
                if (auto it = ts.find(id); it != ts.end()) t = *it;
            }
        }
        const std::string key = kidsKeyOf(id, t);
        const bool saved = kidsList.set(key, d);
        if (key != id) kidsList.set(id, 0);   // an older decision filed under the bare id must not outvote this one
        // The child asked for it and is waiting: this decision is the answer (the TV shows it to the child).
        if (d != 0) kidsAsks.settle(id, d > 0 ? "yes" : "no", "tv", umpgw::kidsNow(envStr("UMP_KIDS_CLOCK")).date, nowMs());
        sendJson(res, json{{"ok", true}, {"id", id}, {"key", key}, {"saved", saved},
                           {"verdict", umpgw::kidsVerdictName(kidsVerdictOf(cap, id, t))}});
    });

    // ---- kids screen time (server/KidsTime.h) ---------------------------------------------------------
    // The TV ticks while a film plays in kids mode; the day's count lives here, so a restart of the TV
    // changes nothing. GET /api/kids/time is also Home Assistant's sensor; /extend its «+15 минут».
    const std::string kidsClock = envStr("UMP_KIDS_CLOCK");   // tests: a fixed "YYYY-MM-DD HH:MM"
    // What the TV last said about its mode (POST /api/kids/mode) — for HA's switch.
    std::mutex kidsTvMu;
    bool kidsTvActive = false;
    long long kidsTvAtMs = 0;
    auto kidsStatusOf = [&](const json &p) -> json {
        const umpgw::KidsNow now = umpgw::kidsNow(kidsClock);
        const std::string pid = p.value("id", std::string());
        const auto day = kidsTime.day(pid, now.date);
        const umpgw::KidsLimits lim = umpgw::KidsLimits::fromJson(p.value("limits", json()));
        json st = umpgw::kidsTimeStatus(lim, day.watchedSec, day.bonusMin, now.weekday, now.minuteOfDay, now.date);
        st["profile"] = pid;
        st["breakUntilMs"] = kidsTime.breakUntil(pid);
        const auto rules = kidsPlayback.rules(pid);
        st["episodeBlocks"] = rules.value("blocked",json::object());
        st["finishEpisode"] = rules.value("finish",json::object());
        // What was watched today, the longest first — Home Assistant's «Мультики на сегодня закончились» names it.
        json top = json::array();
        const json today = umpgw::kidsReport(lim, kidsTime.history(pid), now.date, 1);   // kept: the loop reads into it
        for (const auto &t : today[0]["titles"]) {
            if (top.size() >= 8) break;
            if (t.value("kind",std::string())=="other") continue;
            top.push_back(json{{"name", t["name"]}, {"kind", t["kind"]}, {"min", (t["sec"].get<long long>() + 30) / 60}});
        }
        st["todayTitles"] = std::move(top);
        // «Попросить у взрослых»: the open asks and those answered within a day — the TV shows the child the answer, the
        // kids settings list them; Home Assistant's notification triggers on askLast, the newest ask whatever its state.
        st["asks"] = kidsAsks.list(pid, nowMs(), 24LL * 3600 * 1000, 10);
        st["asksOpen"] = kidsAsks.openCount(pid);
        st["askLast"] = kidsAsks.newestId(pid);
        {
            std::lock_guard<std::mutex> lk(pinAlarmMu);
            st["pinLocks"] = pinAlarmDate == now.date ? pinAlarmCount : 0;   // today
            st["pinLockAt"] = pinAlarmAtMs;                                   // ms; 0 = never since the gateway started
        }
        std::lock_guard<std::mutex> lk(kidsTvMu);
        st["tvKidsMode"] = kidsTvActive;
        st["tvSeenAgoSec"] = kidsTvAtMs > 0 ? (nowMs() - kidsTvAtMs) / 1000 : -1;
        return st;
    };
    // The kids profile a request names (?profile= or the X-UMP-Profile header), or null.
    auto kidsProfileOf = [&](const httplib::Request &req) -> json {
        const std::string want = req.has_param("profile") ? req.get_param_value("profile")
                                                          : umpgw::kidsPercentDecode(req.get_header_value("X-UMP-Profile"));
        if (want.empty()) return nullptr;
        std::lock_guard<std::mutex> lk(profilesMutex);
        for (const auto &p : profiles)
            if (p.is_object() && p.value("isKids", false)
                && (p.value("id", std::string()) == want || p.value("name", std::string()) == want)) return p;
        return nullptr;
    };
    // POST /api/kids/tick {sec, id?, name?, poster?, s?, e?}: from the TV, in kids mode, while a film plays — and what
    // plays, for the grown-ups' «Что смотрели» (GET /api/kids/report).
    auto kidsTick = [&](const httplib::Request &req, httplib::Response &res) {
        const json p = kidsProfileOf(req);
        if (!p.is_object()) { sendError(res, "not a kids profile", 400); return; }
        const json b = json::parse(req.body, nullptr, false);
        const int sec = b.is_object() && b.contains("sec") && b["sec"].is_number_integer() ? b["sec"].get<int>() : 30;
        const umpgw::KidsNow now = umpgw::kidsNow(kidsClock);
        if (b.is_object() && b.contains("intervals")) {
            long long ack = 0;
            const auto limits = umpgw::KidsLimits::fromJson(p.value("limits", json()));
            try {
                const auto id = p.value("id",std::string());
                std::lock_guard lock(profilesMutex);
                if (viewerProfiles.retiredLocked(id,0)) { sendError(res,"unknown viewer",404); return; }
                if (!kidsTime.deliver(id, now.date, limits, b.value("device",std::string()), b["intervals"], ack,
                                      viewerProfiles.cutoffLocked(id))) {
                    sendError(res, "Не удалось записать интервалы просмотра", 503); return;
                }
            } catch (const json::exception &) { sendError(res, "invalid viewing intervals", 400); return; }
            auto reply = kidsStatusOf(p);
            reply["ack"] = ack;
            sendJson(res, reply);
            return;
        }
        kidsTime.tick(p.value("id", std::string()), now.date, sec, nowMs(), umpgw::KidsWatch::fromJson(b),
                      umpgw::KidsLimits::fromJson(p.value("limits", json())).minutesOn(now.weekday));
        sendJson(res, kidsStatusOf(p));
    }; 
    householdPost("/api/kids/tick", kidsTick);
    householdPost("/api/kids/intervals", kidsTick);
    // GET /api/kids/time[?profile=]: the day's status of that kids profile, or of the first one.
    server.Get("/api/kids/time", [&](const httplib::Request &req, httplib::Response &res) {
        json p = kidsProfileOf(req);
        if (!p.is_object()) {
            std::lock_guard<std::mutex> lk(profilesMutex);
            if (const json *f = kidsProfileLocked(req.has_param("profile") ? req.get_param_value("profile") : std::string())) p = *f;
        }
        if (!p.is_object()) { sendError(res, "no kids profile", 404); return; }
        sendJson(res, kidsStatusOf(p));
    });
    // GET /api/kids/report[?profile=&days=7]: «Что смотрели» — day by day, the latest first, how long and what (each title
    // with its minutes and episodes); up to 14 days. Reading only: the TV's kids settings, where it is shown, ask the PIN.
    server.Get("/api/kids/report", [&](const httplib::Request &req, httplib::Response &res) {
        json p = kidsProfileOf(req);
        if (!p.is_object()) {
            std::lock_guard<std::mutex> lk(profilesMutex);
            if (const json *f = kidsProfileLocked(req.has_param("profile") ? req.get_param_value("profile") : std::string())) p = *f;
        }
        if (!p.is_object()) { sendError(res, "no kids profile", 404); return; }
        const int days = req.has_param("days") ? std::clamp(std::atoi(req.get_param_value("days").c_str()), 1, 14) : 7;
        const std::string pid = p.value("id", std::string());
        const umpgw::KidsNow now = umpgw::kidsNow(kidsClock);
        sendJson(res, json{{"profile", pid}, {"today", now.date},
                           {"days", umpgw::kidsReport(umpgw::KidsLimits::fromJson(p.value("limits", json())),
                                                      kidsTime.history(pid), now.date, days)}});
    });
    // POST /api/kids/extend {minutes, pin?, profile?}: minutes more for today. With a PIN (the TV's
    // «+15 минут») it is checked like every PIN; without one it is a grown-up's device on the LAN —
    // Home Assistant, the phone — the same trust as the remote's {"action":"kids"}.
    householdPost("/api/kids/playback/event", [&](const httplib::Request &req, httplib::Response &res) {
        const auto pid=childIdFor(req);
        const auto b=json::parse(req.body,nullptr,false);
        if (pid.empty() || !b.is_object()) { sendError(res,"missing viewer",400); return; }
        const auto event=b.value("event",std::string());
        if (event!="started" && event!="closed") { sendError(res,"unknown playback event",400); return; }
        if (!kidsPlayback.event(pid,b.value("id",std::string()),b.value("session",std::string()),event)) {
            sendError(res,"Ошибка записи",503); return;
        }
        sendJson(res,{{"ok",true}});
    });
    householdPost("/api/kids/playback/rule", [&](const httplib::Request &req, httplib::Response &res) {
        const auto b=json::parse(req.body,nullptr,false);
        if (!b.is_object() || !b.contains("pin") || !b["pin"].is_string()) { sendError(res,"Нужен PIN",403); return; }
        std::lock_guard lock(profilesMutex);
        const auto *p=kidsProfileLocked(b.value("profile",std::string()));
        if (!p) { sendError(res,"no kids profile",404); return; }
        const auto pid=p->value("id",std::string());
        if (const auto r=pinTry("profile:"+pid,pinHashOf(*p),fnv1aHex(pid+":"+b["pin"].get<std::string>())); r) { pinRefuse(r,res); return; }
        const auto id=b.value("id",std::string()), action=b.value("action",std::string());
        const int se=b.value("s",0),ep=b.value("e",0);
        if (id.empty() || id.size()>4096 || se<1 || ep<1) { sendError(res,"Нужна серия",400); return; }
        bool ok=false;
        if (action=="block" || action=="allow") ok=kidsPlayback.setEpisode(pid,id,se,ep,action=="block");
        else if (action=="finish" && kidsPlayback.allowedEpisode(pid,id,se,ep)) {
            const auto session=b.value("session",std::string());
            if (!session.empty() && session.size()<=80)
                ok=kidsPlayback.finishGrant(pid,id,se,ep,umpgw::kidsNow(kidsClock).date,session);
        } else { sendError(res,"unknown rule",400); return; }
        if (!ok) { sendError(res,"Ошибка записи",503); return; }
        sendJson(res,{{"ok",true},{"rules",kidsPlayback.rules(pid)}});
    });
    householdPost("/api/kids/break", [&](const httplib::Request &req, httplib::Response &res) {
        const auto b=json::parse(req.body,nullptr,false);
        const auto p=kidsProfileOf(req);
        if (!p.is_object() || !b.is_object()) { sendError(res,"missing kids profile",400); return; }
        const auto pid=p.value("id",std::string());
        const auto end=b.value("end",false);
        if (end) {
            if (!b.contains("pin") || !b["pin"].is_string()) { sendError(res,"Нужен PIN",403); return; }
            if (const auto r=pinTry("profile:"+pid,pinHashOf(p),fnv1aHex(pid+":"+b["pin"].get<std::string>())); r) {
                pinRefuse(r,res); return;
            }
        }
        const auto now=nowMs();
        const auto lim=umpgw::KidsLimits::fromJson(p.value("limits",json()));
        const auto until=std::clamp(b.value("untilMs",now),now,now+60000LL*lim.breakMin);
        if (!kidsTime.setBreak(pid,umpgw::kidsNow(kidsClock).date,until,end,
                               std::min(now,b.value("startedMs",0LL)),now)) { sendError(res,"Ошибка записи",503); return; }
        sendJson(res,kidsStatusOf(p));
    });
    householdPost("/api/kids/extend", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "body must be a JSON object", 400); return; }
        const int minutes = b.contains("minutes") && b["minutes"].is_number_integer() ? b["minutes"].get<int>() : 15;
        if (minutes < 1 || minutes > 240) { sendError(res, "minutes must be 1..240", 400); return; }
        json p;
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            const json *f = kidsProfileLocked(b.value("profile", std::string()));
            if (!f) { sendError(res, "no kids profile", 404); return; }
            p = *f;
            if (b.contains("pin")) {
                const std::string pid = p.value("id", std::string());
                if (const int r = pinTry("profile:" + pid, pinHashOf(p), fnv1aHex(pid + ":" + b.value("pin", std::string()))); r != 0) {
                    pinRefuse(r, res); return;
                }
            }
        }
        const umpgw::KidsNow now = umpgw::kidsNow(kidsClock);
        kidsTime.extend(p.value("id", std::string()), now.date, minutes,
                        umpgw::KidsLimits::fromJson(p.value("limits", json())).minutesOn(now.weekday));
        std::cout << "Kids: +" << minutes << " min for today (" << (b.contains("pin") ? "PIN on the TV" : "a grown-up's device") << ")" << std::endl;
        sendJson(res, kidsStatusOf(p));
    });
    // POST /api/kids/mode {active, profile?}: the TV says whether it is in kids mode (on every change and with its
    // status checks), so Home Assistant's switch shows the TV's real state. The answer carries the kids profile's
    // limits: out of kids mode too the TV must know when the mode turns itself on («Сам включается»).
    householdPost("/api/kids/mode", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("active") || !b["active"].is_boolean()) { sendError(res, "body must contain active", 400); return; }
        {
            std::lock_guard<std::mutex> lk(kidsTvMu);
            kidsTvActive = b["active"].get<bool>();
            kidsTvAtMs = nowMs();
        }
        json out{{"ok", true}};
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            if (const json *p = kidsProfileLocked(b.contains("profile") && b["profile"].is_string() ? b["profile"].get<std::string>()
                                                                                                    : std::string()))
                out["limits"] = umpgw::KidsLimits::fromJson(p->value("limits", json())).toJson();
        }
        sendJson(res, out);
    });

    // ---- «Попросить у взрослых» (server/KidsAsk.h) ------------------------------------------------------------
    // The kids profile a request is about: the one it names (?profile= or X-UMP-Profile), else `want`, else the first.
    auto kidsProfileOr = [&](const httplib::Request &req, const std::string &want) -> json {
        json p = kidsProfileOf(req);
        if (p.is_object()) return p;
        std::lock_guard<std::mutex> lk(profilesMutex);
        if (const json *f = kidsProfileLocked(want)) return *f;
        return nullptr;
    };
    auto capOf = [](const json &p) {
        return p.contains("maxAge") && p["maxAge"].is_number_integer() && p["maxAge"].get<int>() >= 0 ? p["maxAge"].get<int>() : 0;
    };
    auto kidsCatalogTitle = [&](const std::string &id) -> json {
        const auto sp = getSnap();
        if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
            const auto &ts = sp->parsed["titles"];
            if (auto it = ts.find(id); it != ts.end() && it->is_object()) return *it;
        }
        return nullptr;
    };
    // GET /api/kids/askable[?profile=]: what the child may ask for — the titles that can play but are not on the kids
    // list (pending, hidden, deny) → {profile, items: [{id, title, orig, verdict}]}. Names only, no pictures: the TV
    // matches «Трой, включи …» against them and never shows them. No music and no YouTube (the grown-ups add those), and
    // nothing above the house-wide cap.
    server.Get("/api/kids/askable", [&](const httplib::Request &req, httplib::Response &res) {
        const json p = kidsProfileOr(req, std::string());
        if (!p.is_object()) { sendError(res, "no kids profile", 404); return; }
        const int cap = capOf(p);
        json items = json::array();
        const auto sp = getSnap();
        if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object())
            for (const auto &[id, t] : sp->parsed["titles"].items()) {
                if (!t.is_object() || !t.value("available", false)) continue;
                if (umpgw::isAudioSource(t.value("source", std::string())) || id.rfind("ytm_", 0) == 0 || id.rfind("ytv_", 0) == 0) continue;
                if (std::max(0, ageOfTitle(id, t)) > parentalCap()) continue;
                const umpgw::KidsVerdict v = kidsVerdictOf(cap, id, t);
                if (umpgw::kidsVisible(v)) continue;
                items.push_back(json{{"id", id}, {"title", t.value("title", std::string())},
                                     {"orig", t.value("origTitle", std::string())}, {"verdict", umpgw::kidsVerdictName(v)}});
            }
        sendJson(res, json{{"profile", p.value("id", std::string())}, {"items", items}});
    });
    // POST /api/kids/ask {id, profile?}: the child asked Трой for that title (the TV, in kids mode) → {state, ask?}:
    // "asked" (the grown-ups' phone hears of it), "already" (asked, no answer yet), "later" (answered «Не сегодня»
    // today), "full" (too many asks), "allowed" (on the kids list after all), "denied" (a grown-up said «Нельзя»).
    householdPost("/api/kids/ask", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        const std::string id = b.is_object() ? b.value("id", std::string()) : std::string();
        if (id.empty()) { sendError(res, "body must contain id", 400); return; }
        const json p = kidsProfileOr(req, b.value("profile", std::string()));
        if (!p.is_object()) { sendError(res, "no kids profile", 404); return; }
        const json t = kidsCatalogTitle(id);
        if (!t.is_object() || !t.value("available", false) || std::max(0, ageOfTitle(id, t)) > parentalCap()) {
            sendError(res, "title not found", 404); return;
        }
        const umpgw::KidsVerdict v = kidsVerdictOf(capOf(p), id, t);
        if (umpgw::kidsVisible(v)) { sendJson(res, json{{"state", "allowed"}}); return; }
        if (v == umpgw::KidsVerdict::Deny) { sendJson(res, json{{"state", "denied"}}); return; }
        std::string poster = t.value("poster", std::string());
        const std::string host = req.get_header_value("Host");
        if (const size_t h = poster.find("__IMGHOST__"); h != std::string::npos) poster.replace(h, 11, host.empty() ? std::string() : "http://" + host);
        json ask;
        const auto r = kidsAsks.ask(p.value("id", std::string()),
                                    json{{"title", id}, {"name", t.value("title", std::string())}, {"poster", poster},
                                         {"age", ageOfTitle(id, t)}},
                                    umpgw::kidsNow(kidsClock).date, nowMs(), &ask);
        std::cout << "Kids: the child asks for \"" << t.value("title", std::string()) << "\" - "
                  << umpgw::KidsAsks::resultName(r) << std::endl;
        json out{{"state", umpgw::KidsAsks::resultName(r)}};
        if (ask.is_object()) { ask.erase("profile"); out["ask"] = std::move(ask); }
        sendJson(res, out);
    });
    // POST /api/kids/answer {ask, decision: "yes"|"later"|"no", pin?}: a grown-up's answer. With a PIN (the TV's kids
    // settings) it is checked like every PIN; without one it is a grown-up's device on the LAN — Home Assistant's
    // notification on the phone — the same trust as «+15 минут» from there; never without one from a TV in kids mode.
    // yes / no change the kids list as «Разрешить детям» / «Скрыть от детей» do. 409 when it was answered already.
    householdPost("/api/kids/answer", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "body must be a JSON object", 400); return; }
        const std::string askId = b.value("ask", std::string()), decision = b.value("decision", std::string());
        if (askId.empty() || !umpgw::KidsAsks::decisionOk(decision)) {
            sendError(res, "body must contain ask and decision: yes, later or no", 400); return;
        }
        const json a = kidsAsks.get(askId);
        if (!a.is_object()) { sendError(res, "ask not found", 404); return; }
        const bool withPin = b.contains("pin");
        if (!withPin && kidsCapFor(req).has_value()) { sendError(res, "a TV in kids mode answers with the PIN", 403); return; }
        int cap = 0;
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            const json *p = kidsProfileLocked(a.value("profile", std::string()));
            if (!p) { sendError(res, "no kids profile", 404); return; }
            const std::string pid = p->value("id", std::string());
            if (withPin) {
                if (const int r = pinTry("profile:" + pid, pinHashOf(*p), fnv1aHex(pid + ":" + b.value("pin", std::string()))); r != 0) {
                    pinRefuse(r, res); return;
                }
            }
            cap = capOf(*p);
        }
        json done;
        const auto r = kidsAsks.answer(askId, decision, withPin ? "tv" : "phone", umpgw::kidsNow(kidsClock).date, nowMs(), &done);
        if (done.is_object()) done.erase("profile");
        if (r == umpgw::KidsAsks::Answer::NotFound) { sendError(res, "ask not found", 404); return; }
        if (r == umpgw::KidsAsks::Answer::Closed && !(decision=="once" && done.value("state",std::string())=="once")) {
            sendJson(res, json{{"error","уже ответили"},{"ask",done}},409); return;
        }
        const std::string title = a.value("title", std::string());
        const json t = kidsCatalogTitle(title);
        if (decision == "once") {
            if (!kidsPlayback.grant(a.value("profile",std::string()),title,askId)) {
                sendError(res,"Не удалось записать разовое разрешение",503); return;
            }
        } else if (decision != "later") {
            const std::string key = kidsKeyOf(title, t);
            kidsList.set(key, decision == "yes" ? 1 : -1);
            if (key != title) kidsList.set(title, 0);
        }
        std::cout << "Kids: the ask for \"" << a.value("name", std::string()) << "\" answered " << decision
                  << (withPin ? " on the TV" : " from a grown-up's device") << std::endl;
        sendJson(res, json{{"ok", true}, {"ask", done}, {"verdict", umpgw::kidsVerdictName(kidsVerdictOf(cap, title, t))}});
    });

    // ---- the kids' YouTube channels and song playlists (stage 6, server/KidsMedia.h) ---------------------
    // GET /api/kids/media: the lists — what the grown-ups' pages need for their «Детям» button. With ?videos=1
    // (the kids screen) each channel also carries its newest videos, `items` (or `error` when YouTube did not
    // answer), and the gateway remembers them as videos the child may play. The channel pages are kept as
    // /api/youtube/channel keeps them, so the grown-ups' browsing and the kids screen share one answer.
    server.Get("/api/kids/media", [&](const httplib::Request &req, httplib::Response &res) {
        json out = kidsMedia.list();
        if (req.has_param("videos") && req.get_param_value("videos") == "1") {
            using Answer = umpgw::YouTubeAnswers::Answer;
            std::vector<std::future<Answer>> asks;
            for (const auto &c : out["channels"]) {
                const std::string id = c.value("id", std::string());
                asks.push_back(std::async(std::launch::async, [&youtube, &youtubeKept, id]() -> Answer {
                    if (!youtube->enabled()) return {503, "YouTube выключен", json()};
                    return umpgw::ytChannelAnswer(*youtube, youtubeKept, id, false, std::string(), 30 * 60 * 1000LL);
                }));
            }
            for (std::size_t i = 0; i < asks.size(); ++i) {
                json &c = out["channels"][i];
                const Answer a = asks[i].get();
                if (a.status != 200) { c["items"] = json::array(); c["error"] = a.error; continue; }
                json items = umpgw::ytChannelVideos(a.body, 30);
                std::vector<std::string> vids;
                for (const auto &v : items) vids.push_back(v.value("id", std::string()));
                kidsMedia.noteVideos(c.value("id", std::string()), vids);
                if (c.value("thumb", std::string()).empty() && a.body.contains("thumb")) c["thumb"] = a.body["thumb"];
                c["items"] = std::move(items);
            }
        }
        sendJson(res, out);
    });
    // POST /api/kids/media {kind: "channel"|"song", on, item: {id, title, thumb} | {ref, title, poster}, pin, profile?}:
    // allow a channel or a playlist for the child, or take it away. Takes the kids profile's PIN, like a title's
    // «Разрешить детям». 409 when the list is full (24 each).
    householdPost("/api/kids/media", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "body must be a JSON object", 400); return; }
        const std::string kind = b.value("kind", std::string());
        if (kind != "channel" && kind != "song") { sendError(res, "kind must be channel or song", 400); return; }
        if (!b.contains("on") || !b["on"].is_boolean()) { sendError(res, "body must contain on", 400); return; }
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            const json *p = kidsProfileLocked(b.value("profile", std::string()));
            if (!p) { sendError(res, "no kids profile", 404); return; }
            const std::string pid = p->value("id", std::string());
            if (const int r = pinTry("profile:" + pid, pinHashOf(*p), fnv1aHex(pid + ":" + b.value("pin", std::string()))); r != 0) {
                pinRefuse(r, res); return;
            }
        }
        const json item = b.contains("item") && b["item"].is_object() ? b["item"] : json::object();
        const bool on = b["on"].get<bool>();
        bool saved = true;
        const auto c = kind == "channel" ? kidsMedia.setChannel(item, on, nowMs(), &saved)
                                         : kidsMedia.setSong(item, on, nowMs(), &saved);
        if (c == umpgw::KidsMedia::Change::Bad) { sendError(res, kind == "channel" ? "bad channel id" : "bad playlist ref", 400); return; }
        if (c == umpgw::KidsMedia::Change::Full) { sendJson(res, json{{"error", "список полон"}, {"change", "full"}}, 409); return; }
        std::cout << "Kids: " << kind << " " << umpgw::KidsMedia::changeName(c) << std::endl;
        json out = kidsMedia.list();
        out["ok"] = true;
        out["change"] = umpgw::KidsMedia::changeName(c);
        out["saved"] = saved;
        sendJson(res, out);
    });

    // ---- web remote relay (#29): phone POSTs a command; the client polls + executes ----------------
    auto identifyDevice = [&](const httplib::Request &req) {
        const auto id = req.get_header_value("X-UMP-Device");
        remoteDevices.seen(id, req.get_header_value("X-UMP-Platform"), req.get_header_value("X-UMP-Build"),
                           req.get_header_value("X-UMP-Built-At"), req.get_header_value("X-UMP-Version"),
                           umpgw::kidsPercentDecode(req.get_header_value("X-UMP-Viewer")), nowMs());
        return id;
    };
    server.Get("/api/builds", [&](const httplib::Request &, httplib::Response &res) {
        std::lock_guard lock(remoteMutex);
        sendJson(res, {{"gateway",{{"build",UMP_BUILD_ID},{"builtAt",UMP_BUILT_AT}}},
                       {"devices",remoteDevices.builds(nowMs())}});
    });
    server.Get("/api/remote/result", [&](const httplib::Request &req, httplib::Response &res) {
        long long seq;
        try { seq = std::stoll(req.get_param_value("seq")); } catch (...) { sendError(res,"invalid sequence",400); return; }
        std::lock_guard lock(remoteMutex);
        const auto result = remoteDevices.result(seq, nowMs());
        if (result.is_null()) { sendError(res,"command not found",404); return; }
        sendJson(res,result);
    });
    auto isServiceAction = [](const std::string &action) {
        return action == "showask" || action == "artask"
            || action == "kv3dask" || action == "kv3dkey" || action == "kv3dres";
    };
    server.Post("/api/remote", [&](const httplib::Request &req, httplib::Response &res) {
        json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("action")) { sendError(res, "body must contain action", 400); return; }
        const std::string action = b.value("action", std::string());
        // «Трой, включи …»: start the TV's search and track 1's link now, not after its next poll.
        if (action == "music") ytmWarmMusic(b.value("arg", json()));
        std::lock_guard<std::mutex> lk(remoteMutex);
        json cmd{{"seq", ++remoteSeq}, {"action", action}, {"arg", b.value("arg", json())}};
        const std::string requested = b.value("target",std::string());
        // Bus actions (showask, artask, kv3dask, kv3dkey, kv3dres) are polled by PC services
        // without X-UMP-Device; never bind them to a player device.
        const bool bus = requested.empty() && isServiceAction(action);
        // The original phone and HA interfaces address the TV without a target field.
        // Keep their old queue when only unidentified clients are connected.
        const std::string target = bus ? std::string()
            : remoteDevices.resolve(requested.empty() ? "tv" : requested, nowMs());
        if (!requested.empty() && target.empty()) { sendError(res, "Устройство пока не подключилось", 503); return; }
        if (!target.empty()) cmd["target"] = target;
        remoteDevices.sent(remoteSeq, target, cmd["action"], cmd["arg"], nowMs());
        remoteCmds.push_back(cmd);
        if (remoteCmds.size() > 100) remoteCmds.erase(remoteCmds.begin(), remoteCmds.begin() + (remoteCmds.size() - 100));
        sendJson(res, json{{"ok", true}, {"seq", remoteSeq}});
        remoteCv.notify_all();
    });
    server.Get("/api/remote/poll", [&](const httplib::Request &req, httplib::Response &res) {
        long long since = 0; try { if (req.has_param("since")) since = std::stoll(req.get_param_value("since")); } catch (...) {}
        int waitS = 0;
        if (req.has_param("wait")) { try { waitS = std::clamp(std::stoi(req.get_param_value("wait")), 0, 25); } catch (...) {} }
        const bool stateWake = req.has_param("stateWake") && req.get_param_value("stateWake") != "0";
        std::unique_lock<std::mutex> lk(remoteMutex);
        const auto device = identifyDevice(req);
        if (waitS > 0) {
            // Any difference from the caller's cursor answers at once: a new command, and also a cursor
            // ABOVE the sequence (a restarted gateway), which the caller resyncs on. A stop wakes the wait
            // (g_wakeLongPolls); it used to be slept in 1 s slices for that, a wakeup a second per held
            // poll for nothing (perf 03.11.2026, G9/G11).
            const long long gen0 = remoteStateGen;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(waitS);
            auto ready = [&] { return remoteSeq != since || (stateWake && remoteStateGen != gen0) || g_shuttingDown.load(); };
            remoteCv.wait_until(lk, until, ready);
        }
        const bool explicitTarget = req.has_param("target");
        const auto target = remoteDevices.resolve(explicitTarget ? req.get_param_value("target") : "tv", nowMs());
        json out = json::array();
        for (const auto &c : remoteCmds) {
            if (c.value("seq", 0LL) <= since) continue;
            const auto cmdTarget = c.value("target", std::string());
            const bool bus = cmdTarget.empty() && isServiceAction(c.value("action", std::string()));
            const bool match = device.empty()
                ? (bus || cmdTarget.empty() || (!target.empty() && cmdTarget == target))
                : (!bus && (cmdTarget.empty() || cmdTarget == device));
            if (match) out.push_back(c);
        }
        // Stale now-playing (client crashed / lost network — it pushes every ~5s) → report nothing rather
        // than freeze the phone on a dead title.
        const bool fresh = remoteStateMs > 0 && nowMs() - remoteStateMs < 30000;
        json body{{"seq", remoteSeq}, {"commands", out}, {"state", fresh ? remoteState : json::object()}};
        if (explicitTarget || !target.empty()) {
            body["state"] = remoteDevices.state(target, nowMs());
            body["profile"] = remoteDevices.profile(target);
        }
        if (req.has_param("wait")) body["wait"] = waitS;   // "this gateway long-polls": the caller may poll again at once
        lk.unlock();
        sendJson(res, body);
    });
    // #10: the running client pushes its now-playing state here on each progress tick / play-state change,
    // so the phone pad can show title + a live progress bar + the play/pause glyph instead of flying blind.
    server.Post("/api/remote/state", [&](const httplib::Request &req, httplib::Response &res) {
        json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "body must be a JSON object", 400); return; }
        // A child's videos stay out of the grown-ups' YouTube history (and so out of their recommendations).
        const bool kids = kidsCapFor(req).has_value();
        if (!kids && req.get_header_value("X-UMP-Session-History")!="1") ytHistory.onState(b);
        std::unique_lock<std::mutex> lk(remoteMutex);
        const auto device = identifyDevice(req);
        long long appliedSeq = 0;
        try { appliedSeq = std::stoll(req.get_header_value("X-UMP-Observed-Seq")); } catch (...) {}
        long long beforePosition = -1;
        try { beforePosition = std::stoll(req.get_header_value("X-UMP-Before-Position")); } catch (...) {}
        remoteDevices.observed(device, b, nowMs(), appliedSeq, beforePosition);
        remoteState = b; remoteStateMs = nowMs();
        const std::string kind = (b.contains("kind") && b["kind"].is_string()) ? b["kind"].get<std::string>() : std::string();
        const bool kindChanged = kind != remoteStateKind;
        if (kindChanged) { remoteStateKind = kind; ++remoteStateGen; }
        lk.unlock();
        if (kindChanged) remoteCv.notify_all();
        sendJson(res, json{{"ok", true}});
    });
    // ---- TV debug-log sink: debug client builds POST {device, lines:[...]} batches here; appended to
    // tv_debug.log next to the other gateway state so TV crashes/stalls are readable on the PC.
    //
    // LINE FORMAT (since 2026-09-23):   YYYY-MM-DD HH:MM:SS [device] <the client's line, unchanged>
    //   e.g.  2026-09-23 08:59:12 [TV-Box] 21:37:24.563 I UmediaDirect: gateway unreachable — …
    // The prefix is the gateway's LOCAL date and time when the batch ARRIVED; the HH:MM:SS.mmm that
    // follows the device is the TV's own clock at the moment it logged the line. The client's lines
    // carry no date, so sessions from different days used to run together and had to be told apart by
    // "the time went backwards" (whats-missing #15). The two clocks also expose a late delivery: a ring
    // buffer from a direct-mode evening, shipped the next morning when the PC came back, reads
    // "2026-09-23 08:59 … 21:37:24" — arrival date, recording time. Everything after the prefix is the
    // old line byte for byte, so `grep "plane fps"` / `grep "\] STAGE"` recipes keep working; only a
    // recipe anchored on "^\[" needs the prefix skipped (`^.{20}\[`). Continuation lines of a
    // multi-line entry (a Java stack trace) stay unprefixed, as before.
    server.Post("/api/debug/log", [&](const httplib::Request &req, httplib::Response &res) {
        static std::mutex dbgLogMutex;
        json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "body must be a JSON object", 400); return; }
        const std::string dev = b.value("device", std::string("?"));
        std::lock_guard<std::mutex> lk(dbgLogMutex);
        const auto path = gwStateRoot() / "tv_debug.log";
        std::error_code ec;
        if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 8u * 1024 * 1024) {
            const auto bak = gwStateRoot() / "tv_debug.log.1";   // keep one rotation, never grow unbounded
            std::filesystem::remove(bak, ec);
            std::filesystem::rename(path, bak, ec);
        }
        char stamp[32] = "0000-00-00 00:00:00";
        {
            const std::time_t t = std::time(nullptr);
            // The Windows CRT keeps localtime's result per thread, so no other thread can overwrite it.
            if (const std::tm *lt = std::localtime(&t)) std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", lt);
        }
        std::ofstream f(path, std::ios::app | std::ios::binary);
        if (b.contains("lines") && b["lines"].is_array()) {
            // Previous TV builds can still send a complete playback URL.
            static const std::regex link(R"url((?:https?|rtsp|rtmp|ftp)://[^\s"'<>]+)url", std::regex::icase);
            for (const auto &l : b["lines"]) {
                if (!l.is_string()) continue;
                const auto &line = l.get_ref<const std::string &>();
                f << stamp << " [" << dev << "] "
                  << (line.find("://") == std::string::npos ? line : std::regex_replace(line, link, "[stream]")) << "\n";
            }
        }
        f.close();
        if (!f) { sendError(res, "Could not save TV diagnostics", 503); return; }
        sendJson(res, json{{"ok", true}});
    });

    // ---- status dashboard (#30) + web remote page (#29) at human-facing HTML routes ---------------
    auto htmlPage = [](const std::string &body) { return std::string("<!doctype html><meta charset=utf-8>"
        "<meta name=viewport content=\"width=device-width,initial-scale=1\">") + body; };
    server.Get("/", [&, htmlPage](const httplib::Request &, httplib::Response &res) {
        std::string h = htmlPage(
            "<title>UmediaPlus Gateway</title>"
            "<style>body{font:15px system-ui;margin:0;background:#0a0b12;color:#eef1f7;padding:24px}"
            "h1{font-size:22px}a{color:#ff9a4d}.card{background:#13151d;border:1px solid #ffffff1a;border-radius:12px;padding:16px;margin:12px 0}"
            "code{color:#9fd}</style>"
            "<h1>UmediaPlus Gateway</h1><div class=card id=stat>Загрузка…</div>"
            "<div class=card><b>Ссылки:</b> <a href=/remote>Пульт</a> · "
            "<a href=/api/catalog>/api/catalog</a> · <a href=/api/library/stats>/api/library/stats</a></div>"
            "<script>fetch('/api/library/stats').then(r=>r.json()).then(s=>{"
            "let by=Object.entries(s.bySource||{}).map(([k,v])=>k+': '+v).join(', ');"
            "document.getElementById('stat').innerHTML='<b>Тайтлов:</b> '+(s.totals?s.totals.titles:0)+"
            "'<br><b>Источники:</b> '+by+'<br><b>Без постера:</b> '+s.missingPosters+"
            "'<br><b>Дубликаты:</b> '+(s.duplicates?s.duplicates.length:0)+"
            "'<br><b>Пропуски серий:</b> '+(s.localMissingEpisodes?s.localMissingEpisodes.length:0);})"
            ".catch(e=>document.getElementById('stat').textContent='offline');</script>");
        res.set_content(h, "text/html; charset=utf-8");
    });
    server.Get("/remote", [&, htmlPage](const httplib::Request &, httplib::Response &res) {
        std::string h = htmlPage(
            "<title>UmediaPlus — пульт</title>"
            "<style>body{font:17px system-ui;margin:0;background:#0a0b12;color:#eef1f7;text-align:center;padding:20px}"
            "button{font:600 18px system-ui;margin:8px;padding:16px 22px;border:0;border-radius:14px;background:#1b1e29;color:#eef1f7}"
            "button:active{background:#ff7a18;color:#111}.big{width:84px}"
            "#bar{height:6px;background:#1b1e29;border-radius:3px;overflow:hidden;margin:6px auto;max-width:360px}"
            "#fill{height:100%;width:0;background:#ff7a18}#np{font-weight:700;min-height:22px}</style>"
            "<h2>Пульт</h2><label>Устройство <select id=target><option value=''>По умолчанию</option></select></label>"
            "<div id=np>—</div><div id=bar><div id=fill></div></div>"
            "<div><button class=big onclick=\"c('seek',-30000)\">−30s</button>"
            "<button class=big onclick=\"c('playpause')\">⏯</button>"
            "<button class=big onclick=\"c('seek',30000)\">+30s</button></div>"
            "<div><button onclick=\"c('vol',-10)\">Тише</button>"
            "<button onclick=\"c('stop')\">⏹ Стоп</button>"
            "<button onclick=\"c('vol',10)\">Громче</button></div>"
            "<div><button onclick=\"c('next')\">След. серия ⏭</button></div>"
            // #38: a D-pad so a phone can drive on-screen navigation (the client maps key→arrow events).
            "<div style=margin-top:14px>"
            "<div><button class=big onclick=\"c('key','up')\">▲</button></div>"
            "<div><button class=big onclick=\"c('key','left')\">◀</button>"
            "<button class=big onclick=\"c('key','ok')\">OK</button>"
            "<button class=big onclick=\"c('key','right')\">▶</button></div>"
            "<div><button class=big onclick=\"c('key','down')\">▼</button>"
            "<button class=big onclick=\"c('key','back')\">⤺ Назад</button></div></div>"
            "<p style=opacity:.5;margin-top:14px><a href=/app style=color:#ff9a4a>Каталог →</a></p>"
            "<p id=s style=opacity:.6></p>"
            "<script>const target=document.getElementById('target'),msg=document.getElementById('s');"
            "let chosen=localStorage.getItem('umpRemoteTarget')||'',pending=0;"
            "target.onchange=()=>{chosen=target.value;localStorage.setItem('umpRemoteTarget',chosen);pending=0;msg.textContent='';poll()};"
            "async function devices(){try{const j=await(await fetch('/api/builds')).json();"
            "const rows=(j.devices||[]).filter(d=>d.online||d.device===chosen);target.length=1;"
            "rows.forEach(d=>target.add(new Option((d.platform==='tv'?'Телевизор':'Компьютер')+' · '+d.device.slice(-6)"
            "+(d.online?'':' · офлайн'),d.device)));target.value=chosen;}catch(e){}}"
            "async function confirm(seq){try{const j=await(await fetch('/api/remote/result?seq='+seq)).json();"
            "if(seq!==pending)return;if(j.confirmed)msg.textContent='Выполнено';else if(j.status==='pending'){setTimeout(()=>confirm(seq),700)}"
            "else msg.textContent='Устройство не подтвердило действие';}catch(e){if(seq===pending)msg.textContent='Нет связи с ПК'}}"
            "async function c(a,arg){try{const r=await fetch('/api/remote',{method:'POST',headers:{'Content-Type':'application/json'},"
            "body:JSON.stringify({action:a,arg:arg,target:target.value})});const j=await r.json();if(!r.ok)throw Error(j.error);"
            "pending=j.seq;msg.textContent='Отправлено';if(['playpause','pause','resume','stop','seek','playTitle'].includes(a))confirm(j.seq);"
            "}catch(e){msg.textContent=e.message||'Нет связи с ПК'}}devices();setInterval(devices,15000);"
            // #10: poll the now-playing state and render title + a live progress bar + the play/pause glyph.
            "function fmt(ms){ms=Math.max(0,ms/1000|0);var m=ms/60|0,s=ms%60;return m+':'+(s<10?'0':'')+s;}"
            "function poll(){fetch('/api/remote/poll?since=0'+(target.value?'&target='+encodeURIComponent(target.value):'')).then(r=>r.json()).then(j=>{var st=j.state||{};"
            "var np=document.getElementById('np');if(st.title){var d=st.durationMs||0,p=st.positionMs||0;"
            "np.textContent=(st.playing===false?'⏸ ':'▶ ')+st.title+(d>0?(' · '+fmt(p)+' / '+fmt(d)):'');"
            "document.getElementById('fill').style.width=(d>0?(100*p/d):0)+'%';}else{np.textContent='—';"
            "document.getElementById('fill').style.width='0';}}).catch(()=>{});}"
            "setInterval(poll,1500);poll();</script>");
        res.set_content(h, "text/html; charset=utf-8");
    });

    // Lightweight web catalog (#32) + cast-a-title (#18): a phone/browser grid of the home rows; tapping a
    // poster POSTs {action:"play", arg:<id>} to the remote queue so the running client opens that title.
    // Read-only + same-origin (rate-limit-exempt like /,/remote), no auth UI — it's the owner's LAN.
    server.Get("/app", [&, htmlPage](const httplib::Request &, httplib::Response &res) {
        std::string h = htmlPage(
            "<title>UmediaPlus — каталог</title>"
            "<style>body{font:15px system-ui;margin:0;background:#0a0b12;color:#eef1f7;padding:14px}"
            "h3{margin:18px 4px 8px;font-size:15px;color:#cfd6e6}.row{display:flex;overflow-x:auto;gap:10px;padding-bottom:6px}"
            ".card{flex:0 0 auto;width:120px;cursor:pointer}.card img,.ph{width:120px;height:170px;border-radius:10px;object-fit:cover;background:#1b1e29;display:block}"
            ".card div{font-size:12px;margin-top:4px;color:#cfd6e6;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
            ".card:active{opacity:.6}#s{position:fixed;bottom:0;left:0;right:0;background:#ff7a18;color:#111;text-align:center;"
            "padding:10px;font-weight:700;transform:translateY(100%);transition:.2s}#s.show{transform:none}</style>"
            "<h2>Каталог <a href=/remote style=color:#ff9a4a;font-size:14px>· пульт</a></h2><div id=rows></div><div id=s></div>"
            "<script>"
            "function cast(id,t){fetch('/api/remote',{method:'POST',headers:{'Content-Type':'application/json'},"
            "body:JSON.stringify({action:'play',arg:id})}).then(()=>{var s=document.getElementById('s');"
            "s.textContent='▶ '+t;s.className='show';setTimeout(()=>s.className='',1800);});}"
            "function esc(x){return (x||'').replace(/[<>&\"]/g,c=>({'<':'&lt;','>':'&gt;','&':'&amp;','\"':'&quot;'}[c]));}"
            "function img(u){return u?('<img loading=lazy src=\"/api/img?u='+encodeURIComponent(u)+'\" onerror=\"this.className=\\'ph\\'\">'):'<div class=ph></div>';}"
            // Use the LIVE snapshot (/api/catalog = {homeRows:[{title,items:[id]}], titles:{id:{title,poster}}}).
            "fetch('/api/catalog').then(r=>r.json()).then(function(cat){var ts=cat.titles||{},H='';(cat.homeRows||[]).forEach(function(row){"
            "if(!row.items||!row.items.length)return;H+='<h3>'+esc(row.title)+'</h3><div class=row>';"
            "row.items.slice(0,30).forEach(function(id){var t=ts[id]||{};var ti=t.title||id;"
            // esc() BOTH id and title (an upstream-server id can contain a quote) + strip ' so neither can
            // break out of the onclick=\"...\" attribute or its JS string literals (review: /app DOM XSS).
            "H+='<div class=card onclick=\"cast(\\''+esc(id).replace(/'/g,\"\")+'\\',\\''+esc(ti).replace(/'/g,\"\")+'\\')\">'+img(t.poster)+'<div>'+esc(ti)+'</div></div>';});"
            "H+='</div>';});document.getElementById('rows').innerHTML=H||'Каталог пуст';}).catch(e=>{document.getElementById('rows').textContent='Каталог недоступен';});"
            "</script>");
        res.set_content(h, "text/html; charset=utf-8");
    });

    // ---- streams: late-binding resolution with source-fallback --------------
    // Shared resolver used by /api/streams and /api/download. Iterates adapters by priority; the first
    // that produces an offer AND resolves a fresh URL wins (degrade, not crash). Fills `body` with the
    // client-facing JSON and exposes url/source/headers for the downloader.
    struct Resolved { bool ok = false; int status = 502; json body; std::string url, source; ump::HttpHeaders headers; };
    // ---- legacy .avi probe: the "video" hint the TV player needs before it picks a decoder ---------
    // Two kinds of old XviD/DivX rip live on umedia. I/P-only encodes (LostFilm's «Сверхъестественное»)
    // hardware-decode perfectly on the TV's video plane; encodes WITH B-frames («Отчаянные домохозяйки»
    // s7 — VirtualDubMod XviD; packed-bitstream DivX) judder there: the Amlogic MPEG-4 decoder + libVLC's
    // mediacodec timing hand the vout pictures ~250 ms "too late" and half of them are dropped
    // (tv_debug.log 2026-08-18 22:33: `plane fps 13–24, lost 45/4s`), while the software decoder plays
    // the same file smoothly. Nothing in the AVI header says which kind a file is — only its coded
    // frames do — so read the first 768 KB (a couple of GOPs) with a Range request through the same
    // CDN headers the player will use, and answer {container, fourcc, width, height, fps, bframes,
    // packed}. Cached per URL for the process life (a re-play, the next episode's siblings, the TV and
    // the desktop all ask about the same files); a failed probe is NOT cached, the next resolve
    // simply tries again. Everything else in the resolve is untouched: no hint on a non-.avi.
    // Codec hints are optional. The PC's route to the CDN can fail while the TV can still read it.
    // Give the probe a short deadline so /api/streams can return the URL before the player times out.
    static ump::HttplibHttpClient aviProbeHttp(/*honorProxy=*/true, /*connectSec=*/2, /*readSec=*/3,
                                               /*keepAlive=*/false, /*maxRequestMs=*/4000);
    static std::mutex aviProbeMutex;
    static std::unordered_map<std::string, json> aviProbeCache;
    auto aviProbeFor = [&](const std::string &url, const ump::HttpHeaders &hdrs) -> json {
        // Only the path's extension counts, never the query string.
        std::string path = url;
        if (auto q = path.find('?'); q != std::string::npos) path.resize(q);
        if (path.size() < 4) return nullptr;
        std::string ext = path.substr(path.size() - 4);
        for (auto &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (ext != ".avi") return nullptr;
        {
            std::lock_guard<std::mutex> lk(aviProbeMutex);
            if (auto it = aviProbeCache.find(url); it != aviProbeCache.end()) return it->second;
        }
        std::string fetchUrl = url;                                  // no-TLS client → http
        if (fetchUrl.rfind("https://", 0) == 0) fetchUrl = "http://" + fetchUrl.substr(8);
        ump::HttpHeaders h = hdrs;
        h["Range"] = "bytes=0-786431";
        auto resp = aviProbeHttp.get(fetchUrl, h);
        if (!resp || resp->status < 200 || resp->status >= 300 || resp->body.empty()) return nullptr;
        // A server that ignores Range answers 200 with the WHOLE file — the head is still the head,
        // httplib just took longer to receive it; use whatever arrived.
        const ump::AviProbe p = ump::probeAviHead(resp->body);
        if (!p.isAvi) return nullptr;
        json v = {{"container", "avi"}, {"fourcc", p.fourcc}, {"width", p.width}, {"height", p.height},
                  {"fps", p.fps}, {"bframes", p.bframes()}, {"packed", p.packedHint},
                  {"scanned", p.videoChunks}};
        std::cout << "avi probe: " << p.fourcc << " " << p.width << "x" << p.height << " " << p.fps
                  << " fps, " << p.videoChunks << " chunks: I" << p.iFrames << " P" << p.pFrames << " B" << p.bFrames
                  << (p.packedHint ? " packed" : "") << " — " << (p.bframes() ? "B-frames -> software decode" : "I/P only")
                  << std::endl;
        std::lock_guard<std::mutex> lk(aviProbeMutex);
        aviProbeCache[url] = v;
        return v;
    };
    // Same probe as aviProbeFor, but for a file already on this disk (a completed download): no Range
    // request, just the head of the file. Cached by path+size so replays cost one map lookup.
    static std::mutex aviLocalMutex;
    static std::unordered_map<std::string, json> aviLocalCache;
    auto aviProbeLocal = [&](const std::string &path) -> json {
        std::string ext = path.size() >= 4 ? path.substr(path.size() - 4) : std::string();
        for (auto &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (ext != ".avi") return nullptr;                     // .mp4/.mkv need no hint (see the call site)
        std::error_code ec;
        const auto sz = std::filesystem::file_size(path, ec);
        const std::string ck = path + "|" + std::to_string(ec ? 0 : sz);
        {
            std::lock_guard<std::mutex> lk(aviLocalMutex);
            if (auto it = aviLocalCache.find(ck); it != aviLocalCache.end()) return it->second;
        }
        std::ifstream f(path, std::ios::binary);
        if (!f) return nullptr;
        std::string head(768 * 1024, '\0');
        f.read(head.data(), static_cast<std::streamsize>(head.size()));
        head.resize(static_cast<size_t>(f.gcount()));
        const ump::AviProbe p = ump::probeAviHead(head);
        if (!p.isAvi) return nullptr;
        json v = {{"container", "avi"}, {"fourcc", p.fourcc}, {"width", p.width}, {"height", p.height},
                  {"fps", p.fps}, {"bframes", p.bframes()}, {"packed", p.packedHint},
                  {"scanned", p.videoChunks}};
        std::lock_guard<std::mutex> lk(aviLocalMutex);
        aviLocalCache[ck] = v;
        return v;
    };
    auto doResolve = [&](const std::string &rawId, int s, int e,
                         umpgw::YtDlpCachePolicy ytCache = umpgw::YtDlpCachePolicy::Legacy,
                         umpgw::YtDlpResolver *playbackYt = nullptr) -> Resolved {
        Resolved R;
        const auto sp = getSnap();
        // Canonical IMDb card → resolve via its best source offer (identity is the tconst; the actual
        // source is an interchangeable detail). For a merged imdb_<tconst>, rid becomes e.g. umedia_5.
        std::string rid = rawId;
        if (auto it = sp->offers.find(rid); it != sp->offers.end() && !it->second.empty()) rid = it->second.front();
        // An "imdb_<tconst>" id never wired to a static source must not reach the adapters (getOffers
        // would fetch a fabricated umedia URL): no umedia, no HDD copy → 404, and the title page offers
        // «В желаемое». (It used to try a Torznab → TorrServer search here — see server/Wanted.h.)
        // A film the umedia matcher found since this snapshot was built (or one outside the catalog that
        // /api/title/resolve looked up) plays from the memo's ref before the splice lands.
        std::string memoRef;
        if (rid.rfind("imdb_", 0) == 0 && !sp->idToRef.count(rid)) {
            if (const auto h = movieMemo.hit(rid.substr(5))) memoRef = h->ref;
            else { R.status = 404; R.body = json{{"error", "title has no playable source"}}; return R; }
        }
        const std::string id = !memoRef.empty() ? memoRef : (sp->idToRef.count(rid) ? sp->idToRef.at(rid) : rid);
        // A TorrServer card from before 2026-10-23 (a «Продолжить» row, an old device's catalog copy):
        // torrents are not a playback source any more.
        if (id.rfind("torr_", 0) == 0) {
            R.status = 404;
            R.body = json{{"error", "торрент больше не источник: добавьте фильм в «Желаемое» и скачайте на HDD"}};
            return R;
        }
        // Source-owned ids carry their adapter's prefix and pass straight through (not via idToRef). Route
        // them ONLY to their owning adapter: otherwise a higher-priority adapter is tried first and, e.g.,
        // UmediaAdapter turns "jelly_<id>"/"plex_<id>" into http://umedia.click/<id> and GETs it —
        // wasting a blocking round-trip and, on any 2xx soft-404, hijacking playback with wrong content.
        auto ownerOf = [](const std::string &x) -> const char * {
            if (x.rfind("jelly_", 0) == 0)         return "jellyfin";
            if (x.rfind("emby_", 0) == 0)          return "emby";
            if (x.rfind("plex_", 0) == 0)          return "plex";
            if (x.rfind("xtream_", 0) == 0)        return "xtream";
            if (x.rfind("subsonic_", 0) == 0)      return "subsonic";
            if (x.rfind("webdav_", 0) == 0)        return "webdav";          // #21
            if (x.rfind("abs_", 0) == 0)           return "audiobookshelf";  // #47
            if (x.rfind("ytm_", 0) == 0)           return "ytmusic";         // YouTube Music (InnerTube)
            if (x.rfind("ytv_", 0) == 0)           return "ytmusic";         // a music video (docs/24 «Клип»)
            // A raw umedia tree URL (the id /api/imdb/lookup hands back for a playable series hit, not
            // registered in idToRef) is umedia-owned: route it ONLY to UmediaAdapter so it isn't probed
            // against every other adapter first (wasted round-trips + soft-404 hijack risk).
            if (x.find("umedia.click") != std::string::npos) return "umedia";
            return nullptr;
        };
        std::vector<std::shared_ptr<ump::ISourceAdapter>> ordered;
        if (const char *owner = ownerOf(id)) {
            if (auto a = sources.get(owner); a && a->enabled()) ordered.push_back(a);
        } else {
            ordered = sources.videoEnabledByPriority();
        }
        if (ordered.empty()) { R.status = 503; R.body = json{{"error", "no source adapter"}, {"retryable", false}}; return R; }
        json tried = json::array();
        // Track the worst failure across attempts so a final 502 becomes an honest, actionable code:
        // a transient (Network/RateLimited/Expired/Parse) → 503 retryable; an auth/geo Blocked → 403;
        // otherwise everything was a real NotFound → 404. Unsupported = "not ours", ignored.
        bool anyRetryable = false, anyBlocked = false, anyReal = false, needsBrowser = false;
        // YouTube Music refused because yt-dlp is paused (bot check / 429 / our hourly cap): say so, and when
        // to come back, instead of a bare "rate_limited" (server/YtDlp.h).
        umpgw::YtDlpThrottle ytPause;
        for (const auto &adapter : ordered) {
            auto offers = adapter->getOffers(id, s, e);
            if (!offers) {
                const ump::SourceError err = offers.error();
                if (err != ump::SourceError::Unsupported) {
                    tried.push_back(json{{"source", adapter->id()}, {"error", sourceErrorStr(err)}});
                    if (err == ump::SourceError::BrowserVerification) needsBrowser = true;
                    else if (sourceErrorRetryable(err)) anyRetryable = true;
                    else if (err == ump::SourceError::Blocked) anyBlocked = true;
                    else anyReal = true;   // NotFound
                }
                continue;
            }
            if (offers->empty()) { tried.push_back(json{{"source", adapter->id()}, {"error", "not_found"}}); anyReal = true; continue; }
            const ump::MediaOffer &offer = offers->front();
            // Resolve YouTube media on the player's route. Cache hints apply to clips only.
            auto &yt = playbackYt ? *playbackYt : *ytResolver;
            const std::string &ytKey = offer.streamRef.empty() ? offer.id : offer.streamRef;
            auto resolved = adapter->id() == "ytmusic"
                ? yt.resolve(ytKey, umpgw::isClipKey(ytKey) ? ytCache : umpgw::YtDlpCachePolicy::Legacy)
                : adapter->resolveStream(offer);
            if (!resolved) {
                const ump::SourceError err = resolved.error();
                json t = json{{"source", adapter->id()}, {"error", sourceErrorStr(err)}};
                if (err == ump::SourceError::RateLimited && adapter->id() == "ytmusic")
                    if (ytPause = yt.throttle(); !ytPause.reason.empty()) t["reason"] = ytPause.reason;
                tried.push_back(std::move(t));
                if (err == ump::SourceError::BrowserVerification) needsBrowser = true;
                else if (sourceErrorRetryable(err)) anyRetryable = true;
                else if (err == ump::SourceError::Blocked) anyBlocked = true;
                else anyReal = true;
                continue;
            }
            json audioArr = json::array();
            for (const auto &a : offer.audio) audioArr.push_back(toJson(a));
            // External subtitle tracks the source resolved (e.g. Jellyfin's separate sub files) — the
            // player attaches them as slaves, same shape as the local /api/streams branch.
            json subsArr = json::array();
            for (const auto &su : offer.subtitleUrls)
                subsArr.push_back(json{{"url", su}, {"lang", std::string()}, {"label", std::string("Субтитры")}});
            json headers = json::object();
            // R.headers (downloader) gets everything; the client-facing `headers` omits upstream auth (#23).
        for (const auto &[k, v] : resolved->headers) { R.headers[k] = v; if (!isSecretHeader(k)) headers[k] = v; }
            R.ok = true; R.status = 200; R.url = resolved->url; R.source = adapter->id();
            R.body = json{
                {"videoUrl", resolved->url},
                {"streams", json::array({json{{"url", resolved->url}, {"quality", offer.quality},
                                              {"source", adapter->id()}}})},
                {"audio", audioArr},
                {"subtitles", subsArr},
                {"container", offer.container},
                {"headers", headers},
                {"expiresAtMs", resolved->expiresAtMs ? json(*resolved->expiresAtMs) : json(nullptr)},
                {"offerId", offer.id},
                {"source", adapter->id()},
            };
            // A YouTube clip: picture and sound apart (+ the single 360p file); /api/streams keeps the pair
            // only for a client that plays a second track along (&av=1).
            if (!resolved->audioUrl.empty()) {
                R.body["audioUrl"] = resolved->audioUrl;
                if (!resolved->fallbackUrl.empty()) R.body["fallbackUrl"] = resolved->fallbackUrl;
                if (!resolved->audioLang.empty()) R.body["audioLang"] = resolved->audioLang;
                // Its other pictures (VP9/AV1, up to 2160p): the handler picks one by the client's &vcaps= and
                // drops the list (docs/25 «4K»).
                if (!resolved->videoVariants.empty()) {
                    json vv = json::array();
                    for (const auto &v : resolved->videoVariants)
                        vv.push_back(json{{"url", v.url}, {"codec", v.codec}, {"height", v.height}, {"fps", v.fps}, {"tbr", v.tbrKbps}});
                    R.body["videoVariants"] = std::move(vv);
                }
            }
            // Legacy .avi: tell the player what kind of rip this is (see aviProbeFor). Fetched with the
            // upstream headers the stream itself needs (umedia's CDN gates on UA/Referer).
            if (json v = aviProbeFor(resolved->url, resolved->headers); !v.is_null())
                R.body["video"] = std::move(v);
            return R;
        }
        // No source produced a stream — pick the most actionable status from what we saw.
        if (anyRetryable && !ytPause.reason.empty()) {
            const long long now = nowMs();
            R.status = 503;
            R.body = json{{"error", umpgw::YtDlpResolver::throttleMessage(ytPause, now)}, {"retryable", true},
                          {"reason", ytPause.reason},
                          {"retryAfterSec", std::max(1LL, (ytPause.untilMs - now + 999) / 1000)}, {"tried", tried}};
        } else if (needsBrowser) {
            R.status = 403;
            R.body = json{{"code", "umedia_browser_verification"}, {"error", "Umedia просит подтвердить доступ в браузере"},
                          {"retryable", false}, {"tried", tried}};
        } else if (anyRetryable) {
            R.status = 503; R.body = json{{"error", "source temporarily unavailable"}, {"retryable", true}, {"tried", tried}};
        } else if (anyBlocked && !anyReal) {
            R.status = 403; R.body = json{{"error", "source blocked (auth/geo)"}, {"retryable", false}, {"tried", tried}};
        } else {
            R.status = 404; R.body = json{{"error", "title not available from any source"}, {"retryable", false}, {"tried", tried}};
        }
        return R;
    };

    // ---- parental control (#4): status + unlock/lock to adult mode (in-memory, optional PIN) -------
    server.Get("/api/parental", [&](const httplib::Request &, httplib::Response &res) {
        sendJson(res, json{{"enabled", parentalMaxAge >= 0}, {"maxAge", parentalMaxAge},
                           {"requiresPin", !parentalPin.empty()}, {"unlocked", parentalUnlocked->load()}});
    });
    server.Post("/api/parental/unlock", [&](const httplib::Request &req, httplib::Response &res) {
        if (parentalMaxAge < 0) { sendError(res, "parental control is not enabled", 400); return; }
        const json b = json::parse(req.body, nullptr, false);
        const std::string pin = (b.is_object() && b.contains("pin")) ? b.value("pin", std::string()) : std::string();
        if (const int r = pinTry("parental", parentalPin, pin); r != 0) { pinRefuse(r, res); return; }
        parentalUnlocked->store(true);
        sendJson(res, json{{"ok", true}, {"unlocked", true}});
    });
    server.Post("/api/parental/lock", [&](const httplib::Request &, httplib::Response &res) {
        parentalUnlocked->store(false);
        sendJson(res, json{{"ok", true}, {"unlocked", false}});
    });

    // Prepare the NEXT episode while this one plays. Entirely server-side on purpose: the television
    // needs no new build to benefit, and by the time an episode ends its successor is usually already
    // converted (an encode measured ~4 minutes against a 43-minute episode). Silent and idempotent —
    // request() drops anything already queued, running or ready, and a title with no next episode, no
    // resolvable source or a disk below the floor simply does not start one.
    // WHICH id a prepared copy is filed under must not depend on WHO asked. The catalog hands the same
    // episode out under a canonical IMDb card id, a "userial_<n>" index and the provider's own ref, and
    // /api/streams rewrites between them mid-request (`rawId = chosen`, below) — so the look-ahead was
    // writing copies under the rewritten id while the lookup, which runs before that rewrite, asked for
    // the id the client sent. Every hit missed: four minutes of CPU and ~350 MB per episode, filed where
    // nothing would ever read them. Resolving through offers/idToRef (both local snapshot lookups, no
    // network — the prepared branch must still answer with the provider unreachable) also fixes the
    // second half of it: "userial_37" is a crawl INDEX and means a different show after a re-crawl,
    // while the ref it points at is stable, and PrepareManager::key() folds that ref down to its cat_id.
    auto prepKey = [&](const std::string &id, int s, int e, const httplib::Request &req) {
        const auto sp = getSnap();
        std::string canon = id;
        if (auto it = sp->offers.find(canon); it != sp->offers.end() && !it->second.empty()) {
            canon = it->second.front();
            if (req.has_param("src")) {
                const std::string want = req.get_param_value("src");
                for (const auto &oid : it->second)
                    if (sourceOfId(oid) == want) { canon = oid; break; }
            }
        }
        if (sourceOfId(canon) == "local") {
            const auto lookup = canon.starts_with("local_series_") ? canon+"|"+std::to_string(s)+"|"+std::to_string(e) : canon;
            if (auto ref=sp->idToRef.find(lookup); ref!=sp->idToRef.end()) {
                auto revisions=sp->projection.find("localRevisions");
                if (revisions!=sp->projection.end() && revisions->contains(ref->second))
                    return ump::PrepareManager::key(ref->second+"@"+(*revisions)[ref->second].get<std::string>(),s,e);
            }
        }
        if (auto it = sp->idToRef.find(canon); it != sp->idToRef.end() && !it->second.empty())
            canon = it->second;
        return ump::PrepareManager::key(canon, s, e);
    };

    auto preparedRevision=[](const std::filesystem::path &path) {
        std::error_code ec;
        const auto size=std::filesystem::file_size(path,ec); if(ec) return std::string();
        const auto stamp=std::filesystem::last_write_time(path,ec); if(ec) return std::string();
        return std::to_string(size)+"_"+std::to_string(stamp.time_since_epoch().count());
    };
    auto attachPreview=[&](json &body,const httplib::Request &req,const std::filesystem::path &path,
                           const std::string &revision,const char *kind,int season,int episode) {
        if (revision.empty()) return;
        const auto id=mediaSamples.add(path,revision,true);
        mediaSamples.warm(id);
        const auto host=req.get_header_value("Host");
        body["previewUrl"]=(host.empty()?std::string():"http://"+host)+"/api/seek-preview?id="+urlEncode(req.get_param_value("id"))
            +"&s="+std::to_string(season)+"&e="+std::to_string(episode)+"&src="+urlEncode(req.get_param_value("src"))
            +"&kind="+kind+"&rev="+id+"&at=";
        const auto info=mediaSamples.info(id);
        if (info.is_object()) body["fileInfo"]=info;
    };
    server.Get("/api/seek-preview",[&](const httplib::Request &req,httplib::Response &res){
        const auto id=req.get_param_value("id");
        int sn=0,en=0,at=0;
        try { sn=std::stoi(req.get_param_value("s"));en=std::stoi(req.get_param_value("e"));at=std::stoi(req.get_param_value("at")); }
        catch (...) { sendError(res,"Invalid preview position",400);return; }
        if (blockedFor(req,id) || (kidsCapFor(req).has_value() &&
            (!kidsAllowsId(*kidsCapFor(req),id) || !kidsPlayback.allowedEpisode(childIdFor(req),id,sn,en)))) {
            sendError(res,"Этот кадр недоступен",403);return;
        }
        const auto snap=getSnap();
        std::filesystem::path path;
        std::string rev;
        if (req.get_param_value("kind")=="prepared") {
            const auto file=prepared.readyFile(prepKey(id,sn,en,req));
            if (!file.empty()) { path=std::filesystem::path(preparedDir)/file;rev=preparedRevision(path); }
        } else {
            auto backing=id;
            if (auto o=snap->offers.find(id);o!=snap->offers.end() && !o->second.empty()) {
                backing=o->second.front();
                for (const auto &candidate:o->second) if (sourceOfId(candidate)==req.get_param_value("src")) {backing=candidate;break;}
            }
            if (backing.starts_with("local_")) {
                auto k=backing.starts_with("local_series_")?backing+"|"+std::to_string(sn)+"|"+std::to_string(en):backing;
                auto ref=snap->idToRef.find(k);
                if (ref!=snap->idToRef.end()) {path=std::filesystem::path(localMediaDir)/ref->second;rev=localRevision(*snap,ref->second);}
            }
        }
        if (rev.empty() || umpgw::MediaSamples::token(path,rev)!=req.get_param_value("rev")) {sendError(res,"Копия изменилась",404);return;}
        const auto image=mediaSamples.frame(req.get_param_value("rev"),at);
        if (image.empty()) {sendError(res,"Кадр пока недоступен",404);return;}
        res.set_header("Cache-Control","private, max-age=86400"); res.set_file_content(image.string(),"image/jpeg");
    });

    // Both clients identify the series from the same public catalogue record.
    auto tvSeriesListing = [&](const std::string &id) -> std::string {
        const auto snap = getSnap();
        std::string offer = id;
        if (auto it = snap->offers.find(id); it != snap->offers.end() && !it->second.empty()) {
            const auto match = std::find_if(it->second.begin(), it->second.end(), [](const auto &candidate) {
                return sourceOfId(candidate) == "umedia";
            });
            if (match == it->second.end()) return {};
            offer = *match;
        }
        if (auto it = snap->idToRef.find(offer); it != snap->idToRef.end())
            return ump::umedia::seriesListingRef(it->second);
        if (offer.starts_with("imdb_"))
            if (auto hit = movieMemo.hit(offer.substr(5))) return ump::umedia::seriesListingRef(hit->ref);
        return ump::umedia::seriesListingRef(offer);
    };
    // Direct umedia.click ref (series listing or movie node) so a client playing a gateway-hosted
    // copy (cache / prepared / download / merged local) can fail over directly if the gateway dies.
    auto umediaDirectRef = [&](const std::string &id) -> std::string {
        const auto adapter = sources.get("umedia");
        if (!adapter || !adapter->enabled()) return {};
        const auto snap = getSnap();
        std::string offer = id;
        if (auto it = snap->offers.find(id); it != snap->offers.end() && !it->second.empty()) {
            const auto match = std::find_if(it->second.begin(), it->second.end(), [](const auto &candidate) {
                return sourceOfId(candidate) == "umedia";
            });
            if (match == it->second.end()) return {};
            offer = *match;
        }
        auto accept = [](std::string ref) -> std::string {
            if (ref.ends_with("#.XML")) ref.resize(ref.size() - 5);
            if (ref.rfind("http://umedia.click", 0) == 0 || ref.rfind("https://umedia.click", 0) == 0)
                return ref;
            return {};
        };
        if (auto it = snap->idToRef.find(offer); it != snap->idToRef.end())
            return accept(it->second);
        if (offer.starts_with("imdb_"))
            if (auto hit = movieMemo.hit(offer.substr(5))) return accept(hit->ref);
        return accept(offer);
    };

    // Queue one original. Existing downloads, active work and completed cache files take precedence.
    auto queueRawCopy = [&](const std::string &key, const std::string &id, int s, int e, const Resolved &R,
                            const std::string &why, bool explicitRetry = false) -> bool {
        if (!rawCacheOn || R.url.empty()) return false;
        const std::string st = rawCache.statusOf(key);
        if (st == "queued" || st == "downloading") return false;
        if (st == "done" && !rawCache.doneFile(key).empty()) return false;
        if (!explicitRetry && rawCache.gaveUp(key)) return false;
        if (!downloads.doneFile(ump::DownloadManager::key(id, s, e)).empty()) return false;   // the user has it
        rawCache.prune(key, /*dryRun=*/false);
        if (!rawCache.start(key, id, s, e, "", R.source, R.url, R.headers)) return false;   // https: not fetchable here
        std::cout << "cache: queued raw s" << s << "e" << e << " " << umpgw::urlExt(R.url) << " (" << key << ") "
                  << why << (st == "error" ? " (resuming a failed transfer)" : "") << std::endl;
        return true;
    };

    auto prepareNext = [&](const std::string &rawId, int s, int e, const httplib::Request &req,
                           umpgw::PlayerEngine engine) {
        if (s <= 0 || e <= 0) return;                     // a movie has no "next episode"
        // YouTube Music: nothing here could use the next track (no raw copy of an https googlevideo
        // link, no conversion of audio), yet each look-ahead resolve was one more yt-dlp run — two per
        // played track, on top of the player's own prefetch of the next one — and those runs are what
        // got the home IP YouTube's bot check on 16.10 (docs/24). The music player prefetches itself.
        if (rawId.rfind("ytm_", 0) == 0) return;
        // WHAT the look-ahead makes depends on who will play it (server/CachePolicy.h): ExoPlayer gets
        // the original files fetched into the raw cache, any container; libVLC (and every APK that
        // does not say) keeps the H.264 conversions of .avi rips it has always had.
        const bool exo = engine == umpgw::PlayerEngine::Exo;
        const bool converterOn = !prepareScript.empty() && !pythonExe.empty();
        if (exo ? !rawCacheOn : !converterOn) return;
        if (prepared.freeBytes() > 0 && prepared.freeBytes() < preparedFloor) {
            std::cout << (exo ? "cache: skipping the raw look-ahead, only " : "prepare: skipping ahead-of-time conversion, only ")
                      << (prepared.freeBytes() / (1024LL * 1024LL * 1024LL)) << " GB free" << std::endl;
            return;
        }
        // The parental cap is enforced per request in /api/streams; re-check it here so an automatic
        // conversion can never materialise a title the active profile is not allowed to see.
        if (blockedFor(req, rawId)) return;
        // LOOK FURTHER THAN ONE EPISODE, AND ACROSS THE SEASON BREAK. Preparing only e+1 left two holes
        // the user watched straight through — measured, six `Decoder stuck` freezes per episode on the raw
        // rip against ZERO on every prepared copy:
        //   * the end of a season. Finishing s07e23 asks the provider for s07e24, gets nothing, and stops
        //     — so s08e01 was never converted and played from the CDN;
        //   * a transient failure. s08e03's encode died on an ETIMEDOUT from the CDN, and with a one-deep
        //     look-ahead nothing ever came back to it before the user got there.
        // Two deep covers both: a failed e+1 is retried while e+1 itself is being watched, and the run
        // continues into the next season once the current one is exhausted.
        // The raw copies go the same two deep and across the same season break: the next episode's
        // file is on this PC before the credits of this one roll, whatever its container — a 1080p .mkv
        // off the LAN has no CDN discontinuity to lose frames on (whats-missing #1).
        std::thread([&, rawId, s, e, req, engine, converterOn, exo] {
            int cs = s, ce = e;
            for (int i = 0; i < prepareAhead; ++i) {
                if (g_shuttingDown) return;
                if (prepared.freeBytes() > 0 && prepared.freeBytes() < preparedFloor) return;
                if (ce == std::numeric_limits<int>::max()) return;
                ++ce;
                if (exo) {
                    const auto key = prepKey(rawId, cs, ce, req);
                    const auto status = rawCache.statusOf(key);
                    if (status == "queued" || status == "downloading" || !rawCache.doneFile(key).empty() || rawCache.gaveUp(key))
                        continue;
                }
                // doResolve() blocks on the provider; that is why this whole loop is off the request thread.
                Resolved R = doResolve(rawId, cs, ce);
                if (!R.ok || R.url.empty()) {
                    if (R.status != 404) {
                        std::cout << "cache: PC lookup s" << cs << "e" << ce << " returned " << R.status << std::endl;
                        return;
                    }
                    if (ce <= 1 || cs == std::numeric_limits<int>::max()) return;
                    cs += 1; ce = 1;                      // season break — the next episode is s+1 e1
                    R = doResolve(rawId, cs, ce);
                    if (!R.ok || R.url.empty()) return;
                }
                // Raw copies only of the provider's CDN files: that is the flaky hop the cache exists for.
                // A Jellyfin/Plex stream is already on the LAN, and "fetch the next torrent episode" would
                // make TorrServer download the whole torrent behind the user's back.
                const umpgw::AheadAction act =
                    umpgw::aheadAction(engine, R.url, converterOn, rawCacheOn && R.source == "umedia");
                if (act == umpgw::AheadAction::Stop) return;   // libVLC: already a format the TV decodes in hardware
                if (act == umpgw::AheadAction::Skip) continue;
                const std::string nkey = prepKey(rawId, cs, ce, req);
                if (act == umpgw::AheadAction::RawCopy) {
                    queueRawCopy(nkey, rawId, cs, ce, R,
                                 "while s" + std::to_string(s) + "e" + std::to_string(e) + " plays (exo)");
                    continue;
                }
                // Queued, running or ready: nothing to do. "error" is different — a gateway restart
                // mid-encode marks the entry failed through no fault of the source (load() does exactly
                // that), and treating that as final meant one restart disabled prepared copies for that
                // episode FOREVER. Retry it, bounded, so a source that truly cannot be converted is not
                // re-attempted on every play.
                const std::string nst = prepared.statusOf(nkey);
                if (nst != "none" && !(nst == "error" && prepared.attemptsOf(nkey) < 3)) continue;
                std::string ua, referer;
                for (const auto &[k, v] : R.headers) {
                    if (k == "User-Agent") ua = v;
                    else if (k == "Referer") referer = v;
                }
                if (prepared.request(nkey, rawId, cs, ce, "", R.url, ua, referer))
                    std::cout << "prepare: queued s" << cs << "e" << ce << " while s" << s << "e" << e
                              << " plays (" << umpgw::engineName(engine) << ")"
                              << (nst == "error" ? " (retry)" : "") << std::endl;
            }
        }).detach();
    };

    auto serveStreams = [&](const httplib::Request &req, httplib::Response &res) {
        const bool localOnly = req.path == "/api/streams/local";
        if (localOnly) res.set_header("Cache-Control", "no-store");
        if (!req.has_param("id")) { sendError(res, "missing query param: id", 400); return; }
        if (!req.has_param("s")) { sendError(res, "missing query param: s", 400); return; }
        if (!req.has_param("e")) { sendError(res, "missing query param: e", 400); return; }
        std::string rawId = req.get_param_value("id");
        int s = 0, e = 0;
        try { s = std::stoi(req.get_param_value("s")); } catch (...) { sendError(res, "param s must be an integer", 400); return; }
        try { e = std::stoi(req.get_param_value("e")); } catch (...) { sendError(res, "param e must be an integer", 400); return; }

        // Parental gate (#4): refuse to resolve a title above the active cap, so a kids profile can't
        // play an 18+ id directly even by guessing it. Unrated/unknown (age 0) always allowed.
        // Per-profile cap as well as the global one: the profile cap used to apply ONLY to
        // /api/catalog, so a kids profile could not SEE an adult title in the shelves but could still
        // play it — search reaches /api/imdb/lookup, which never filtered, and the id went straight
        // here. The catalog cap is a floor, not the whole gate.
        if (blockedFor(req, rawId)) { sendError(res, "заблокировано родительским контролем", 403); return; }
        // Use the original identity even when the catalog later rewrites it to another offer.
        const std::string ckey = prepKey(rawId, s, e, req);
        umpgw::LocalCopies have;
        have.prepared = prepared.readyFile(ckey);
        have.download = downloads.doneFile(ump::DownloadManager::key(rawId, s, e));
        have.cache = rawCache.doneFile(ckey);
        const bool waitingForFile = localOnly && have.prepared.empty() && have.download.empty() && have.cache.empty();
        if (const auto cap=kidsCapFor(req)) {
            const auto pid=childIdFor(req);
            if (!kidsPlayback.allowedEpisode(pid,rawId,s,e)) { sendError(res,"Этот выпуск скрыт взрослыми",403); return; }
            if (rawId.rfind("ytv_",0)!=0 && rawId.rfind("ytm_",0)!=0 && !kidsAllowsId(*cap,rawId)) {
                const auto session = req.get_param_value("viewSession");
                if (!kidsPlayback.reserve(pid,rawId,s,e,session,waitingForFile)) {
                    sendError(res,"Для этого просмотра нужно разрешение взрослых",403); return;
                }
            }
        }
        if (waitingForFile) { res.status = 204; return; }

        // alt=<torznab link>: the player's old «Источник» menu streaming a torrent release instead of the
        // title's own source. Torrents are not a playback source since 2026-10-23 (server/Wanted.h); an
        // APK from before says why in that menu instead of silently playing the default source again.
        if (req.has_param("alt")) {
            sendError(res, "торренты больше не источник — раздачу можно скачать на HDD через «Желаемое» на ПК", 410);
            return;
        }

        // WHICH ENGINE will play the answer (server/CachePolicy.h). Remembered PER DEVICE for the
        // continue-row sweeper, which has no request of its own to ask: it follows the television (the
        // latest caller that is not this PC), so the desktop client or an emulator run cannot flip what
        // the television's «Продолжить» gets prepared.
        const umpgw::PlayerEngine engine =
            umpgw::parsePlayerEngine(req.has_param("player") ? req.get_param_value("player") : std::string());
        {
            const bool local = umpgw::isThisMachine(req.remote_addr, req.local_addr);
            const umpgw::PlayerEngine was = lastEngine.last();
            const bool knew = lastEngine.known();
            const bool devChanged = lastEngine.seen(engine, nowMs(), req.remote_addr, local);
            const umpgw::PlayerEngine now = lastEngine.last();
            if (devChanged || !knew || now != was)
                std::cout << "cache: " << (req.remote_addr.empty() ? std::string("?") : req.remote_addr)
                          << (local ? " (this PC)" : "") << " plays with " << umpgw::engineName(engine)
                          << "; background prefetch follows " << umpgw::engineName(now)
                          << (knew && now != was ? std::string(" (was ") + umpgw::engineName(was) + ")" : std::string())
                          << " of " << (lastEngine.lastDevice().empty() ? std::string("?") : lastEngine.lastDevice())
                          << " — the continue row makes "
                          << (now == umpgw::PlayerEngine::Exo ? "raw copies" : "H.264 copies of .avi rips")
                          << std::endl;
        }

        // What is already on this PC for the episode. All three are keyed BEFORE any canonical-offer
        // rewrite: the prepared copy and the raw cache by the canonical episode key (prepKey — the same
        // identity whoever asks), the user's download by the id the client sent (as it always was).
        const std::string hostBase = [&] {
            const std::string host = req.get_header_value("Host");
            return host.empty() ? std::string() : ("http://" + host);
        }();
        umpgw::StreamPick pick = umpgw::pickStream(engine, have);
        // The raw copy is about to be handed out: claim it (lookup + eviction guard under one lock), so a
        // look-ahead transfer finishing right now cannot prune() the very file this answer names. Gone
        // in the meantime → decide again without it (the CDN), never a /cache URL that 404s.
        if (pick == umpgw::StreamPick::Cache) {
            have.cache = rawCache.claim(ckey);
            if (have.cache.empty()) pick = umpgw::pickStream(engine, have);
        }
        if (localOnly && pick == umpgw::StreamPick::Upstream && !have.prepared.empty())
            pick = umpgw::StreamPick::Prepared;
        if (engine == umpgw::PlayerEngine::Exo && !have.prepared.empty() && pick != umpgw::StreamPick::Prepared)
            std::cout << "cache: s" << s << "e" << e << " -> " << umpgw::pickName(pick)
                      << " for exo (prefers the original)" << std::endl;

        // Direct fallback ref computed on the original id (before canonical-offer rewrite below),
        // omitted for one-viewing kids reservations that must stay gated on the gateway.
        const bool oneViewingKids = [&] {
            const auto cap = kidsCapFor(req);
            return cap && rawId.rfind("ytv_", 0) != 0 && rawId.rfind("ytm_", 0) != 0 && !kidsAllowsId(*cap, rawId);
        }();
        const std::string fallbackRef = oneViewingKids ? std::string() : umediaDirectRef(rawId);

        // libVLC prefers this H.264 file. Exo can also play it if Umedia requires browser verification.
        auto sendPrepared = [&](const std::string &pf) {
            const std::string url = hostBase + "/conv/" + pf;
            // The hint describes the NEW file, not the rip it came from: with the OLD one the client
            // would apply legacy-.avi handling (software decode, B-frame workaround) to an H.264 mp4.
            // It deliberately carries no fps/width/height — those exist to pre-pin the surface and
            // request a matching panel mode for the software path, neither of which a hardware-decoded
            // mp4 needs. If a 24p-capable display ever turns up, put them here: the encoder knows both.
            json vhint = json{{"container", "mp4"}, {"fourcc", "avc1"}, {"bframes", false},
                              {"prepared", true}};
            json body = json{
                {"videoUrl", url},
                {"streams", json::array({json{{"url", url}, {"quality", "prepared"}, {"source", "prepared"}}})},
                {"audio", json::array()}, {"container", "mp4"}, {"headers", json::object()},
                {"expiresAtMs", nullptr}, {"source", "prepared"}, {"offline", true}, {"video", vhint}};
            if (!fallbackRef.empty()) body["directRef"] = fallbackRef;
            const auto frameSource=std::filesystem::path(preparedDir)/pf;
            attachPreview(body,req,frameSource,preparedRevision(frameSource),"prepared",s,e);
            if (json c = credits.creditsFor(ckey); !c.is_null()) body["credits"] = std::move(c);
            if (json i = intro.introFor(ckey); !i.is_null()) body["intro"] = std::move(i);
            sendJson(res, body);
            // Keep the cache under budget, never evicting what was just handed out.
            prepared.prune(ckey, /*dryRun=*/false);
        };
        if (pick == umpgw::StreamPick::Prepared) {
            sendPrepared(have.prepared);
            if (!localOnly) prepareNext(rawId, s, e, req, engine);
            credits.request(ckey, rawId, s, e, "", "", "");   // no-op once analysed; the file is local
            intro.request(ckey, rawId, s, e, "", "", "");
            return;
        }

        // Prefer a local download (plays during an internet outage; TV still reaches this PC on LAN), and
        // after it a raw look-ahead copy — both are the ORIGINAL bytes, served the same way, with the same
        // on-disk probe. (The download is checked on the id the client sent, before any canonical-offer
        // rewrite; the cache copy on the canonical key.)
        if (pick == umpgw::StreamPick::Download || pick == umpgw::StreamPick::Cache) {
            const bool fromCache = pick == umpgw::StreamPick::Cache;
            const std::string &lf = fromCache ? have.cache : have.download;
            const std::string dir = fromCache ? rawCacheDir : downloads.dir();
            const std::string url = hostBase + (fromCache ? "/cache/" : "/dl/") + lf;
            const char *src = fromCache ? "cache" : "download";
            json body = json{
                {"videoUrl", url},
                {"streams", json::array({json{{"url", url}, {"quality", "local"}, {"source", src}}})},
                {"audio", json::array()}, {"container", ""}, {"headers", json::object()},
                {"expiresAtMs", nullptr}, {"source", src}, {"offline", true}};
            if (!fallbackRef.empty()) body["directRef"] = fallbackRef;
            // The same file probe the CDN path attaches — read straight off the disk here. Without it a
            // DOWNLOADED B-frame XviD rip played WORSE than the streamed one: the client picks its decoder
            // from this hint, and with the hint missing it hands the rip to the TV's hardware MPEG-4
            // decoder, which drops about half the pictures on B-frames (the "missing 250 ms" signature).
            // A transcoded file simply is not an AVI, so it gets no hint and keeps the hardware
            // path — which is exactly right for it.
            if (json v = aviProbeLocal((std::filesystem::path(dir) / lf).string()); !v.is_null())
                body["video"] = std::move(v);
            if (json c = credits.creditsFor(ckey); !c.is_null()) body["credits"] = std::move(c);
            if (json i = intro.introFor(ckey); !i.is_null()) body["intro"] = std::move(i);
            sendJson(res, body);
            if (fromCache) {   // claim() above already put it out of eviction's reach for the next hours
                std::cout << "cache: s" << s << "e" << e << " served from the raw cache to "
                          << umpgw::engineName(engine) << " (" << lf << ")" << std::endl;
            }
            if (s > 0 && e > 0) {
                credits.request(ckey, rawId, s, e, (std::filesystem::path(dir) / lf).string(), "", "");
                intro.request(ckey, rawId, s, e, (std::filesystem::path(dir) / lf).string(), "", "");
            }
            // The look-ahead keeps going from a LAN copy too (the exo raw cache is only this deep because
            // the previous episode asked for it). The libVLC path never looked ahead from a download and
            // still does not; from a raw-cache copy it does, as it would have from the CDN.
            if (!localOnly && (engine == umpgw::PlayerEngine::Exo || fromCache))
                prepareNext(rawId, s, e, req, engine);
            return;
        }

        // A cache file may have vanished between lookup and claim. A background check stops here.
        if (localOnly) { res.status = 204; return; }

        // Canonical IMDb card → resolve via an offer, so the local_/dlna_/adapter branches below (and
        // doResolve) see a concrete source id. Default to the best (front) offer; if the client asked for
        // a specific source via &src=, prefer that offer — progress still keys on the canonical id, so
        // cross-source/cross-device "continue" is unaffected by a manual source pick.
        {
            const auto sp = getSnap();
            if (auto it = sp->offers.find(rawId); it != sp->offers.end() && !it->second.empty()) {
                std::string chosen = it->second.front();
                if (req.has_param("src")) {
                    const std::string want = req.get_param_value("src");
                    for (const auto &oid : it->second)
                        if (sourceOfId(oid) == want) { chosen = oid; break; }
                }
                rawId = chosen;
            }
        }

        // A local media file on this PC — served over the LAN via the /local mount (built from the
        // request Host, so the URL is reachable from whatever device is asking). A "local_" id is
        // self-contained: it never falls through to the source adapters (which can't resolve it).
        // A series episode is keyed "<id>|<season>|<episode>"; a movie is keyed by its id alone.
        // A local music track: served over the LAN via the /music mount (keyed "<id>|<s>|<e>").
        if (rawId.rfind("music_", 0) == 0) {
            const std::string key = rawId + "|" + std::to_string(s) + "|" + std::to_string(e);
            const auto sp = getSnap();
            auto it = sp->idToRef.find(key);
            if (it == sp->idToRef.end()) { sendError(res, "music track not found", 404); return; }
            const std::string host = req.get_header_value("Host");
            const std::string url = (host.empty() ? std::string() : ("http://" + host)) + "/music/" + urlEncodePath(it->second);
            sendJson(res, json{
                {"videoUrl", url}, {"streams", json::array({json{{"url", url}, {"quality", ""}, {"source", "music"}}})},
                {"audio", json::array()}, {"container", ""}, {"headers", json::object()},
                {"expiresAtMs", nullptr}, {"source", "music"}});
            return;
        }
        // A podcast episode: the stored ref IS the episode's audio URL — play it directly.
        if (rawId.rfind("podcast_", 0) == 0) {
            const std::string key = rawId + "|" + std::to_string(s) + "|" + std::to_string(e);
            const auto sp = getSnap();
            auto it = sp->idToRef.find(key);
            if (it == sp->idToRef.end()) { sendError(res, "podcast episode not found", 404); return; }
            sendJson(res, json{
                {"videoUrl", it->second}, {"streams", json::array({json{{"url", it->second}, {"quality", ""}, {"source", "podcast"}}})},
                {"audio", json::array()}, {"container", ""}, {"headers", json::object()},
                {"expiresAtMs", nullptr}, {"source", "podcast"}});
            return;
        }
        // A DLNA item: the stored ref is the media server's direct <res> URL — play it directly.
        if (rawId.rfind("dlna_", 0) == 0) {
            const auto sp = getSnap();
            auto it = sp->idToRef.find(rawId);
            if (it == sp->idToRef.end()) { sendError(res, "dlna item not found", 404); return; }
            sendJson(res, json{
                {"videoUrl", it->second}, {"streams", json::array({json{{"url", it->second}, {"quality", ""}, {"source", "dlna"}}})},
                {"audio", json::array()}, {"container", ""}, {"headers", json::object()},
                {"expiresAtMs", nullptr}, {"source", "dlna"}});
            return;
        }

        if (rawId.rfind("local_", 0) == 0) {
            const std::string key = rawId.rfind("local_series_", 0) == 0
                ? (rawId + "|" + std::to_string(s) + "|" + std::to_string(e)) : rawId;
            const auto sp = getSnap();
            auto it = sp->idToRef.find(key);
            if (it == sp->idToRef.end()) { sendError(res, "local file not found in catalog", 404); return; }
            const std::string fileRel = it->second;
            const std::string host = req.get_header_value("Host");
            const std::string hostBase = host.empty() ? std::string() : ("http://" + host);
            std::string url = hostBase + "/local/" + urlEncodePath(fileRel);
            auto revs = sp->projection.find("localRevisions");
            if (revs != sp->projection.end() && revs->contains(fileRel)) url += "?v=" + (*revs)[fileRel].get<std::string>();
            // Sidecar subtitles next to the file (.srt/.ass/...) — the player loads them as slaves.
            json subs = json::array();
            for (const auto &sub : findSidecarSubs(localMediaDir, fileRel)) {
                subs.push_back(json{{"url", hostBase + "/local/" + urlEncodePath(sub.rel)},
                                    {"lang", sub.lang},
                                    {"label", sub.lang.empty() ? std::string("Субтитры") : sub.lang}});
            }
            json body = json{
                {"videoUrl", url},
                {"streams", json::array({json{{"url", url}, {"quality", ""}, {"source", "local"}}})},
                {"audio", json::array()}, {"subtitles", subs}, {"container", ""},
                {"headers", json::object()}, {"expiresAtMs", nullptr}, {"source", "local"}};
            if (!fallbackRef.empty()) body["directRef"] = fallbackRef;
            attachPreview(body,req,std::filesystem::path(localMediaDir)/fileRel,localRevision(*sp,fileRel),"local",s,e);
            if (json c = credits.creditsFor(ckey); !c.is_null()) body["credits"] = std::move(c);
            sendJson(res, body);
            if (s > 0 && e > 0)
                credits.request(ckey, rawId, s, e, (std::filesystem::path(localMediaDir) / fileRel).string(), "", "");
            if (s > 0 && e > 0)
                intro.request(ckey, rawId, s, e, (std::filesystem::path(localMediaDir) / fileRel).string(), "", "");
            return;
        }

        if (req.get_param_value("resolver") == "tv" && s > 0 && e > 0 && parentalMaxAge < 0 && !kidsCapFor(req)) {
            const auto src = req.get_param_value("src");
            const auto adapter = sources.get("umedia");
            const auto listing = (src.empty() || src == "umedia") && adapter && adapter->enabled()
                               ? tvSeriesListing(rawId) : std::string();
            if (!listing.empty()) {
                json plan{{"ref",listing},{"s",s},{"e",e},{"prepared",!have.prepared.empty()}};
                if (auto c = credits.creditsFor(ckey); !c.is_null()) plan["credits"] = std::move(c);
                if (auto i = intro.introFor(ckey); !i.is_null()) plan["intro"] = std::move(i);
                sendJson(res, {{"tvSeries",std::move(plan)}});
                return;
            }
        }
        const std::string ytRefresh = req.get_param_value("ytrefresh");
        const auto ytCache = ytRefresh == "0" ? umpgw::YtDlpCachePolicy::Reuse
                           : ytRefresh == "1" ? umpgw::YtDlpCachePolicy::Refresh
                                              : umpgw::YtDlpCachePolicy::Legacy;
        Resolved R = doResolve(rawId, s, e, ytCache, clientYtResolver(req).get());
        if (!R.ok && R.body.is_object() && R.body.value("code", std::string()) == "umedia_browser_verification") {
            // Recheck after the network round trip. A conversion or eviction can finish meanwhile.
            if (const auto file = prepared.readyFile(ckey); !file.empty()) {
                sendPrepared(file);
                return;
            }
            R.body["watchLocalCopy"] = true;
            R.body["allowInAppCheck"] = !kidsCapFor(req).has_value() && parentalCap() == std::numeric_limits<int>::max();
        }
        // A clip's 720p/1080p are picture-only (docs/24 «Клип»). A client that says it plays a separate
        // sound track along (&av=1: ExoPlayer merges it, libVLC adds it as a slave) gets the pair; any
        // other gets the one file with sound (360p) — never a silent picture.
        if (R.ok && R.body.contains("audioUrl")) {
            const bool av = req.has_param("av") && req.get_param_value("av") == "1";
            const std::string single = R.body.value("fallbackUrl", std::string());
            if (!av && !single.empty()) {
                R.url = single;
                R.body["videoUrl"] = single;
                R.body["streams"] = json::array({json{{"url", single}, {"quality", "360p"}, {"source", R.source}}});
                R.body.erase("audioUrl");
                R.body.erase("audioLang");   // the single file's own sound, whichever language it is
            }
            R.body.erase("fallbackUrl");
            // A picture taller than the 1080p H.264 one, when the client says its hardware decodes it
            // (&vcaps=, client-qt/src/VideoCaps.h; umpgw::pickVideoVariant): YouTube has 1440p/2160p in VP9
            // and AV1 only. Only with the separate sound (&av=1) — those pictures have none of their own.
            if (av && R.body.contains("videoVariants") && req.has_param("vcaps")) {
                ump::ResolvedStream rs;
                rs.url = R.body.value("videoUrl", std::string());
                for (const auto &v : R.body["videoVariants"])
                    rs.videoVariants.push_back(ump::ResolvedStream::VideoVariant{v.value("url", std::string()), v.value("codec", std::string()),
                                                                                 v.value("height", 0), v.value("fps", 0), v.value("tbr", 0.0)});
                if (const auto *pick = umpgw::pickVideoVariant(rs, req.get_param_value("vcaps"))) {
                    R.url = pick->url;
                    R.body["videoUrl"] = pick->url;
                    R.body["streams"] = json::array({json{{"url", pick->url}, {"quality", std::to_string(pick->height) + "p"},
                                                          {"source", R.source}}});
                    R.body["videoCodec"] = pick->codec;
                    std::cout << "streams: " << rawId << " -> " << pick->codec << " " << pick->height << "p" << pick->fps
                              << " (vcaps " << req.get_param_value("vcaps") << ")" << std::endl;
                }
            }
        }
        if (R.body.is_object()) R.body.erase("videoVariants");   // internal: never to a client
        // What is already known about the credits (and the opening) rides along with the stream, so the
        // common case (an analysed or estimated episode) costs the player no second request. The opening
        // is NOT looked for off the CDN: that would read the whole file a second time next to the
        // look-ahead; it is found once the raw copy lands (rawCache.setOnDone).
        if (R.ok && s > 0 && e > 0) {
            if (json c = credits.creditsFor(ckey); !c.is_null()) R.body["credits"] = std::move(c);
            if (json i = intro.introFor(ckey); !i.is_null()) R.body["intro"] = std::move(i);
        }
        if (R.body.is_object() && R.body.contains("retryAfterSec"))
            res.set_header("Retry-After", std::to_string(R.body["retryAfterSec"].get<long long>()));
        sendJson(res, R.body, R.status);
        if (R.ok) {
            prepareNext(rawId, s, e, req, engine);
            // Analyse THIS episode straight off the CDN: it takes well under a minute, the episode
            // runs forty, and the player polls /api/credits for the answer while it plays. Not a YouTube
            // Music track: audio has no credits picture, and every fetch of its link is more traffic
            // from this IP to a service that is already counting (docs/24).
            if (s > 0 && e > 0 && !R.url.empty() && R.source != "ytmusic") {
                std::string ua, referer;
                for (const auto &[hk, hv] : R.headers) {
                    if (hk == "User-Agent") ua = hv;
                    else if (hk == "Referer") referer = hv;
                }
                credits.request(ckey, rawId, s, e, R.url, ua, referer);
            }
        }
    };
    server.Get("/api/streams", serveStreams);
    server.Get("/api/streams/local", serveStreams);

    // ---- prepared copies ----------------------------------------------------
    // Status of every conversion, for a client that wants to show it and for diagnosing from a browser.
    // What the background preparation does NOW, by the engine it follows (CachePolicy.h): "raw"
    // (ExoPlayer: original files into /cache), "transcode" (libVLC/old APKs: H.264 copies of .avi), "off".
    auto prefetchMode = [&]() -> std::string {
        if (lastEngine.last() == umpgw::PlayerEngine::Exo) return rawCacheOn ? "raw" : "off";
        return (!prepareScript.empty() && !pythonExe.empty()) ? "transcode" : "off";
    };
    server.Get("/api/prepared", [&](const httplib::Request &, httplib::Response &res) {
        sendJson(res, json{{"items", prepared.list()},
                           {"bytes", prepared.bytesOnDisk()},
                           {"freeBytes", prepared.freeBytes()},
                           {"budgetBytes", preparedBudget},
                           {"converter", prepareScript.empty() ? json(nullptr) : json(prepareScript)},
                           {"engine", umpgw::engineName(lastEngine.last())},
                           {"prefetch", prefetchMode()}});
    });
    // ---- raw look-ahead cache (/cache) -----------------------------------------------------------
    // The cache's state for a browser / the Projects-control agent: every entry (queued, downloading
    // with bytes/total, done, error), the space it takes against its budget, and which engine it is
    // working for. Read-only.
    server.Get("/api/cache", [&](const httplib::Request &, httplib::Response &res) {
        sendJson(res, json{{"engine", umpgw::engineName(lastEngine.last())},
                           {"engineKnown", lastEngine.known()},
                           {"engineAtMs", lastEngine.atMs()},
                           {"engineDevice", lastEngine.lastDevice()},
                           {"devices", lastEngine.describe()},
                           {"prefetch", prefetchMode()},
                           {"enabled", rawCacheOn},
                           {"items", rawCache.list()},
                           {"bytes", rawCache.bytesOnDisk()},
                           {"budgetBytes", rawCache.budget()},
                           {"freeBytes", rawCache.freeBytes()},
                           {"floorBytes", preparedFloor},
                           {"rateLimitBytesPerSec", rawCache.rateLimit()},
                           {"lookAhead", prepareAhead},
                           {"continueCards", prepareContinue}});
    });
    // Reconcile the cache directory with its manifest (?dryRun=1 reports only). Never touches a transfer
    // that is queued or running, nor a failed one's partial (kept for resuming) — DownloadManager::reconcile.
    server.Post("/api/cache/cleanup", [&](const httplib::Request &req, httplib::Response &res) {
        const bool dry = req.has_param("dryRun") && req.get_param_value("dryRun") != "0";
        json out = rawCache.reconcile(dry);
        out["prune"] = rawCache.prune(std::string(), dry);
        sendJson(res, out);
    });
    // Retry an existing PC prefetch without starting playback, changing progress or fetching other episodes.
    server.Post("/api/cache/retry", [&](const httplib::Request &req, httplib::Response &res) {
        if (req.remote_addr.rfind("127.", 0) != 0 && req.remote_addr != "::1") {
            sendError(res, "Повтор предзагрузки доступен на ПК", 403); return;
        }
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("key") || !b["key"].is_string()) {
            sendError(res, "expected a cache key", 400); return;
        }
        const std::string key = b["key"];
        for (const auto &entry : rawCache.list()) {
            if (entry.at("key") != key) continue;
            const std::string id = entry.at("id");
            if (blockedFor(req, id)) { sendError(res, "заблокировано родительским контролем", 403); return; }
            const int s = entry.at("s"), e = entry.at("e");
            const std::string status = rawCache.statusOf(key);
            if (status == "queued" || status == "downloading" || !rawCache.doneFile(key).empty()) {
                if (status == "queued") rawCache.prioritizeQueued(key);
                sendJson(res, json{{"status", status}}); return;
            }
            if (!rawCacheOn || status != "error" || entry.at("source") != "umedia" || s <= 0 || e <= 0) {
                sendError(res, "нет неудавшейся предзагрузки серии", 409); return;
            }
            const long long free = rawCache.freeBytes();
            if (free > 0 && free < preparedFloor) { sendError(res, "на диске мало места", 507); return; }
            const Resolved R = doResolve(id, s, e);
            if (!R.ok) { sendJson(res, R.body, R.status ? R.status : 502); return; }
            if (R.source != "umedia" || !umpgw::isPlainHttp(R.url)) {
                sendError(res, "источник недоступен для предзагрузки", 409); return;
            }
            const bool started = queueRawCopy(key, id, s, e, R, "PC cache retry", true);
            const auto now = rawCache.statusOf(key);
            if (now == "queued") rawCache.prioritizeQueued(key);
            if (!started && now != "queued" && now != "downloading" && now != "done") {
                sendError(res, "не удалось поставить серию в очередь кэша", 409); return;
            }
            sendJson(res, json{{"status", now}}); return;
        }
        sendError(res, "серия отсутствует в кэше", 404);
    });
    // Ask for one explicitly. The automatic path (prepareNext) covers normal watching; this is for
    // "prepare this now" and for tests.
    server.Post("/api/prepare", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "expected a JSON object", 400); return; }
        const std::string id = b.value("id", std::string());
        const int s = b.value("s", 0), e = b.value("e", 0);
        if (id.empty()) { sendError(res, "missing id", 400); return; }
        if (prepareScript.empty() || pythonExe.empty()) {
            sendError(res, "конвертер недоступен: нужен Python с PyAV (pip install av)", 503); return;
        }
        if (blockedFor(req, id)) {
            sendError(res, "заблокировано родительским контролем", 403); return;
        }
        if (prepared.freeBytes() > 0 && prepared.freeBytes() < preparedFloor) {
            sendError(res, "на диске мало места для конвертации", 507); return;
        }
        const std::string k = prepKey(id, s, e, req);
        if (!prepared.readyFile(k).empty()) { sendJson(res, json{{"status", "ready"}}); return; }
        Resolved R = doResolve(id, s, e);
        if (!R.ok || R.url.empty()) { sendJson(res, R.body, R.status ? R.status : 502); return; }
        if (!worthPreparing(R.url)) {
            sendError(res, "этот источник "
                           "уже в формате, "
                           "который телевизор "
                           "декодирует аппаратно", 409);
            return;
        }
        std::string ua, referer;
        for (const auto &[hk, hv] : R.headers) {
            if (hk == "User-Agent") ua = hv;
            else if (hk == "Referer") referer = hv;
        }
        const bool started = prepared.request(k, id, s, e, b.value("title", std::string()), R.url, ua, referer);
        sendJson(res, json{{"started", started}, {"status", prepared.statusOf(k)}});
    });
    server.Post("/api/prepare/delete", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        if (!b.is_object()) { sendError(res, "expected a JSON object", 400); return; }
        const std::string id = b.value("id", std::string());
        if (id.empty()) { sendError(res, "missing id", 400); return; }
        prepared.remove(prepKey(id, b.value("s", 0), b.value("e", 0), req));
        sendJson(res, json{{"ok", true}});
    });

    // ---- where the credits begin ---------------------------------------------
    // The player asks here when the stream it was handed carried no `credits` yet (the analysis still
    // running, or never requested — an episode opened before this existed). Answers what is known and,
    // if nothing was ever requested for the episode, finds its source and queues the analysis the same
    // way /api/streams would have. Without params: the whole index, for a browser.
    server.Get("/api/credits", [&](const httplib::Request &req, httplib::Response &res) {
        if (!req.has_param("id")) {
            sendJson(res, json{{"items", credits.list()},
                               {"analyser", creditsScript.empty() ? json(nullptr) : json(creditsScript)}});
            return;
        }
        const std::string id = req.get_param_value("id");
        int s = 0, e = 0;
        try {
            s = std::stoi(req.get_param_value("s"));
            e = std::stoi(req.get_param_value("e"));
        } catch (...) { sendError(res, "params s and e must be integers", 400); return; }
        if (blockedFor(req, id)) { sendError(res, "заблокировано родительским контролем", 403); return; }
        const std::string k = prepKey(id, s, e, req);
        json body = credits.describe(k);
        // The opening rides along (Intro.h): {status, intro?} under its own keys, so a client that only
        // knows about credits sees nothing new.
        {
            json ib = intro.describe(k);
            body["introStatus"] = ib.value("status", std::string("unknown"));
            if (ib.contains("intro")) body["intro"] = std::move(ib["intro"]);
        }
        sendJson(res, body);
        if (s <= 0 || e <= 0 || pythonExe.empty()) return;
        const bool wantCredits = !creditsScript.empty() && credits.wantsAnalysis(k);
        // The opening is only ever hashed from a copy on this disk (see the CDN branch of /api/streams).
        const bool wantIntro = !introScript.empty() && intro.wantsAnalysis(k);
        if (!wantCredits && !wantIntro) return;
        // Finding the source may block on the provider — off the request thread, like prepareNext.
        std::thread([&, id, s, e, k, req, wantCredits, wantIntro] {
            if (g_shuttingDown.load()) return;
            auto both = [&](const std::string &path) {
                if (wantCredits) credits.request(k, id, s, e, path, "", "");
                if (wantIntro) intro.request(k, id, s, e, path, "", "");
            };
            if (!prepared.readyFile(k).empty()) { both(""); return; }
            if (std::string cf = rawCache.doneFile(k); !cf.empty()) {
                both((std::filesystem::path(rawCacheDir) / cf).string());
                return;
            }
            if (std::string lf = downloads.doneFile(ump::DownloadManager::key(id, s, e)); !lf.empty()) {
                both((std::filesystem::path(downloads.dir()) / lf).string());
                return;
            }
            if (!wantCredits) return;   // nothing local: no opening analysis; the credits may still use the CDN
            std::string rid = id;
            {
                const auto sp = getSnap();
                if (auto it = sp->offers.find(rid); it != sp->offers.end() && !it->second.empty())
                    rid = it->second.front();
                if (rid.rfind("local_", 0) == 0) {
                    const std::string lk = rid.rfind("local_series_", 0) == 0
                        ? (rid + "|" + std::to_string(s) + "|" + std::to_string(e)) : rid;
                    if (auto it = sp->idToRef.find(lk); it != sp->idToRef.end())
                        both((std::filesystem::path(localMediaDir) / it->second).string());
                    return;
                }
            }
            Resolved R = doResolve(rid, s, e);
            if (!R.ok || R.url.empty()) return;
            std::string ua, referer;
            for (const auto &[hk, hv] : R.headers) {
                if (hk == "User-Agent") ua = hv;
                else if (hk == "Referer") referer = hv;
            }
            credits.request(k, id, s, e, R.url, ua, referer);
        }).detach();
    });
    // The whole opening index, for a browser: what was found, how many siblings each answer rests on.
    server.Get("/api/intro", [&](const httplib::Request &, httplib::Response &res) {
        sendJson(res, json{{"items", intro.list()}, {"streams", intro.streamDir()},
                           {"detector", introScript.empty() ? json(nullptr) : json(introScript)}});
    });

    // ---- offline downloads --------------------------------------------------
    server.Get("/api/downloads", [&](const httplib::Request &, httplib::Response &res) {
        sendJson(res, downloads.list());
    });
    // Reconcile the manifest vs the cache dir (#39): drop entries whose file is gone, sweep stray files
    // (incl. leftover .tmp). ?dryRun=1 reports without deleting.
    server.Post("/api/downloads/cleanup", [&](const httplib::Request &req, httplib::Response &res) {
        const bool dry = req.has_param("dryRun") && req.get_param_value("dryRun") != "0";
        sendJson(res, downloads.reconcile(dry));
    });
    server.Post("/api/download", [&](const httplib::Request &req, httplib::Response &res) {
        json body = json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object() ||
            !body.contains("id") || !body.contains("s") || !body.contains("e")) {
            sendError(res, "body must contain id, s, e", 400); return;
        }
        std::string rawId; int s = 0, e = 0; std::string title;
        try {
            rawId = body.at("id").get<std::string>();
            s = body.at("s").get<int>(); e = body.at("e").get<int>();
            title = body.value("title", rawId);
        } catch (...) { sendError(res, "invalid field types", 400); return; }

        // Parental check FIRST: it is the security gate, and ordering it after the "already local"
        // business rule meant an 18+ local title answered 400 without the gate ever being consulted.
        // Same-shaped 400 either way, so nothing about the title leaks — but the gate must be the
        // thing that decides, not an accident of which validation happens to run first.
        if (blockedFor(req, rawId)) { sendError(res, "заблокировано родительским контролем", 403); return; }   // #4
        if (rawId.rfind("local_", 0) == 0) { sendError(res, "local files are already on this PC", 400); return; }

        Resolved R = doResolve(rawId, s, e);
        if (!R.ok) { sendJson(res, R.body, R.status); return; }
        const std::string k = ump::DownloadManager::key(rawId, s, e);
        if (!downloads.start(k, rawId, s, e, title, R.source, R.url, R.headers)) {
            sendError(res, "source is not directly downloadable (https/no-TLS)", 409); return;
        }
        sendJson(res, json{{"ok", true}, {"key", k}});
    });
    // Resume a failed download (I6): re-resolve the URL (late-bound — it may have expired) and continue
    // from the bytes already on disk. start() detects the errored partial and sends a Range request.
    server.Post("/api/download/retry", [&](const httplib::Request &req, httplib::Response &res) {
        json body = json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object() ||
            !body.contains("id") || !body.contains("s") || !body.contains("e")) {
            sendError(res, "body must contain id, s, e", 400); return;
        }
        std::string rawId; int s = 0, e = 0;
        try { rawId = body.at("id").get<std::string>(); s = body.at("s").get<int>(); e = body.at("e").get<int>(); }
        catch (...) { sendError(res, "invalid field types", 400); return; }
        // "retry" is not merely resuming something already allowed: DownloadManager::start does
        // `entries_[k]`, which MATERIALISES an entry for an id that was never queued — so without this
        // check /api/download/retry was an unguarded alias for /api/download, bypassing both the
        // global and the per-profile cap that the real endpoint enforces four lines apart from here.
        if (blockedFor(req, rawId)) { sendError(res, "заблокировано родительским контролем", 403); return; }
        const std::string k = ump::DownloadManager::key(rawId, s, e);
        const long long have = downloads.partialBytes(k);
        Resolved R = doResolve(rawId, s, e);
        if (!R.ok) { sendJson(res, R.body, R.status); return; }
        if (!downloads.start(k, rawId, s, e, body.value("title", rawId), R.source, R.url, R.headers)) {
            sendError(res, "source is not directly downloadable (https/no-TLS)", 409); return;
        }
        sendJson(res, json{{"ok", true}, {"key", k}, {"resumedFrom", have}});
    });
    server.Post("/api/download/delete", [&](const httplib::Request &req, httplib::Response &res) {
        json body = json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object() ||
            !body.contains("id") || !body.contains("s") || !body.contains("e")) {
            sendError(res, "body must contain id, s, e", 400); return;
        }
        try {
            downloads.remove(ump::DownloadManager::key(
                body.at("id").get<std::string>(), body.at("s").get<int>(), body.at("e").get<int>()));
        } catch (...) { sendError(res, "invalid field types", 400); return; }
        sendJson(res, json{{"ok", true}});
    });

    // Queue current and next seasons for the shared image-cache worker.
    const bool prewarmOn = umediaCatalogMode && envStr("UMP_IMG_PREWARM") != "0";
    std::atomic<bool> prewarmStop{false};
    std::mutex prewarmMu;
    std::condition_variable prewarmCv;
    std::deque<std::pair<std::string, int>> prewarmSeasons;
    bool prewarmRequested = false;
    auto warmSeriesArt = [&](const std::string &tc, int season, bool hasNext) {
        if (!prewarmOn) return;
        {
            std::lock_guard<std::mutex> lk(prewarmMu);
            for (int s = season + (hasNext ? 1 : 0); s >= season; --s) {
                const auto key = std::make_pair(tc, s);
                std::erase(prewarmSeasons, key);
                prewarmSeasons.push_front(key);
            }
            if (prewarmSeasons.size() > 16) prewarmSeasons.resize(16);
            prewarmRequested = true;
        }
        prewarmCv.notify_one();
    };

    // ---- umedia: live browse + search (real catalogue from the paid provider) ----------------
    // browse(ref="") -> root tv.xml; otherwise ref is a playlist_url. Returns catalog candidates
    // (title/ref/poster/year/genres) the client can render directly — no external metadata provider.
    server.Get("/api/umedia/browse", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string ref = req.has_param("ref") ? req.get_param_value("ref") : std::string();
        auto results = umedia->browse(ref);
        if (!results) { sendError(res, "umedia browse failed", 502); return; }
        sendJson(res, toJsonArray(*results));
    });

    // YouTube Music (docs/24): an album or a playlist is a one-season "series" whose tracks are its
    // episodes. The catalog carries the track list of every card on the shelf; any other one — a
    // voice-search hit, a «Продолжить» card the daily shelf refresh has dropped — is listed here straight
    // from InnerTube: one browse, metadata only, never yt-dlp. The rows are the shelf's own
    // (episodeTreeOf), so the music player's queue looks the same either way. A lone song is a movie (no
    // listing), and an album has no season 2.
    auto ytmSeries = [&](const std::string &ref, int season, const std::string &imghost, httplib::Response &res) {
        if (ref.rfind("ytm_album_", 0) != 0 && ref.rfind("ytm_pl_", 0) != 0) {
            sendJson(res, json{{"seasons", 0}, {"episodes", json::array()}});
            return;
        }
        if (season != 1) { sendError(res, "season out of range", 404); return; }
        // A playlist's rows carry their own covers, proxied ("__IMGHOST__/api/img?u=…"): point them at
        // the host the client reached us on, as /api/catalog does for the whole catalog.
        const auto send = [&](json rows) {
            for (auto &row : rows)
                if (row.is_object())
                    if (auto st = row.find("still"); st != row.end() && st->is_string()) {
                        std::string u = st->get<std::string>();
                        if (size_t p = u.find("__IMGHOST__"); p != std::string::npos && !imghost.empty()) { u.replace(p, 11, imghost); *st = u; }
                    }
            sendJson(res, json{{"seasons", 1}, {"episodes", std::move(rows)}});
        };
        json published;   // on the shelf: the catalog has the list already, nothing to ask upstream…
        {
            const auto sp = getSnap();
            const json &cat = sp->parsed;
            if (cat.is_object())
                if (auto eps = cat.find("episodes"); eps != cat.end() && eps->is_object())
                    if (auto byId = eps->find(ref); byId != eps->end() && byId->is_object())
                        if (auto s1 = byId->find("1"); s1 != byId->end() && s1->is_array() && !s1->empty())
                            published = *s1;
        }
        // …unless its rows predate the per-track artist and length (a shelf published by an older build,
        // until the refresh after a start replaces it): those are asked for again, the old list stays the
        // answer if InnerTube does not give a new one.
        const bool current = !published.empty() && published[0].is_object() && published[0].contains("durSec");
        if (current || (!published.empty() && !ytmusic->enabled())) { send(std::move(published)); return; }
        if (!ytmusic->enabled()) { sendError(res, "youtube music source disabled", 503); return; }
        ump::SourceError err = ump::SourceError::NotFound;
        json tree = episodeTreeOf(ytmTrackTuples(*ytmusic, ref, &err));
        if (auto s1 = tree.find("1"); s1 != tree.end() && !s1->empty()) { send(std::move(*s1)); return; }
        if (!published.empty()) { send(std::move(published)); return; }
        // 404: InnerTube lists no tracks for it. A transient failure says so, worth asking again later.
        sendJson(res, json{{"error", std::string("youtube music: ") + sourceErrorStr(err)},
                           {"retryable", sourceErrorRetryable(err)}},
                 err == ump::SourceError::NotFound ? 404 : sourceErrorRetryable(err) ? 503 : 502);
    };

    // Fully resolve a umedia SERIES node: real season count + the episode list for one season. The
    // /api/imdb/lookup search results carry only a placeholder (seasons=1, no episodes) because
    // browsing every hit at search time is too slow — so the client calls this lazily when the user
    // opens the title (and again on a season switch) to replace the placeholder with real data.
    //
    // Accepts EITHER a literal umedia `ref` (playlist_url — the historical path, used by search-result
    // titles whose id already IS a live cat_id) OR a catalog `id` (a canonical imdb_<tconst> merged-identity
    // id, used by titles from the cross-source merge). The `id` path reuses the exact offers->idToRef
    // lookup chain doResolve() already uses for playback (main.cpp ~3938), so an imdb_-prefixed id resolves
    // to the SAME real umedia source used to actually stream it — fixing the fake 8-episode placeholder
    // that previously showed for season>=2 on merged-identity titles (only season 1 was pre-baked into the
    // catalog by resolveSeries at catalog-build time).
    server.Get("/api/umedia/series", [&](const httplib::Request &req, httplib::Response &res) {
        // Kids mode: only an allowed card's episodes — asked for by its id, or by a ref that is the
        // source of an allowed card (directly, or as one of a canonical card's offers).
        if (const auto kc = kidsCapFor(req)) {
            bool ok = false;
            const auto sp = getSnap();
            const std::string asked = req.has_param("ref") ? req.get_param_value("ref")
                                    : req.has_param("id") ? req.get_param_value("id") : std::string();
            if (asked.rfind("ytm_", 0) == 0) {   // a song playlist: only an allowed one (stage 6)
                ok = kidsMedia.hasSong(asked);
            } else if (req.has_param("ref")) {
                const std::string r = req.get_param_value("ref");
                for (const auto &[cid, cref] : sp->idToRef) {
                    if (cref != r) continue;
                    ok = kidsAllowsId(*kc,cid) || kidsPlayback.visible(childIdFor(req),cid);
                    for (const auto &[card, oids] : sp->offers)
                        if (!ok && std::find(oids.begin(), oids.end(), cid) != oids.end()) ok = kidsAllowsId(*kc,card) || kidsPlayback.visible(childIdFor(req),card);
                    if (ok) break;
                }
            } else if (req.has_param("id")) {
                ok = kidsAllowsId(*kc,req.get_param_value("id")) || kidsPlayback.visible(childIdFor(req),req.get_param_value("id"));
            }
            if (!ok) { sendError(res, "недоступно в детском режиме", 403); return; }
        }
        std::string ref = req.has_param("ref") ? req.get_param_value("ref") : std::string();
        // A YouTube Music card is its own ref (source-owned, never in idToRef — as in doResolve).
        if (ref.empty() && req.has_param("id") && req.get_param_value("id").rfind("ytm_", 0) == 0)
            ref = req.get_param_value("id");
        if (ref.empty() && req.has_param("id")) {
            const auto sp = getSnap();
            std::string rid = req.get_param_value("id");
            // Canonical imdb_<tconst> -> best (or explicitly &src=-requested) source id, same as doResolve().
            if (auto it = sp->offers.find(rid); it != sp->offers.end() && !it->second.empty()) {
                std::string chosen = it->second.front();
                if (req.has_param("src")) {
                    const std::string want = req.get_param_value("src");
                    for (const auto &oid : it->second)
                        if (sourceOfId(oid) == want) { chosen = oid; break; }
                }
                rid = chosen;
            }
            auto refIt = sp->idToRef.find(rid);
            if (refIt == sp->idToRef.end()) { sendError(res, "no umedia source for id", 404); return; }
            ref = refIt->second;
        }
        if (ref.empty()) { sendError(res, "missing query param: ref or id", 400); return; }
        int wantSeason = 1;
        if (req.has_param("season")) { try { wantSeason = std::stoi(req.get_param_value("season")); } catch (...) {} }
        if (wantSeason < 1) wantSeason = 1;
        const std::string host = req.get_header_value("Host");
        const std::string imghost = host.empty() ? std::string() : ("http://" + host);
        if (ref.rfind("ytm_", 0) == 0) { ytmSeries(ref, wantSeason, imghost, res); return; }
        // Which series is this, as an IMDb tconst? A title opened from search or from a continue card
        // arrives as a bare cat_id ref with an EMPTY imdbId (tv_debug.log: `Player: restart for
        // {…cat_id=6062…,"imdbId":""}`) — that is why those title pages never got names or frames. In
        // this order:
        //   1. the catalog title behind &id= when it carries its OWN tconst (chart card, merge, pin);
        //   2. the resolver on the ref's crawl record (RU title and its '/' halves, original title,
        //      year, country);
        //   3. the client's &imdbId=;
        //   4. the resolver on the catalog title's own names.
        // The resolver outranks the client (review 2026-09-23), the rule the continue row already
        // follows: a client stores the tconst this reply hands back and sends it with every later ask,
        // so client-first would pin a resolver guess forever — a resolver fix could never take a wrong
        // namesake back. A guessed id is marked "imdbIdSource":"resolver" in the reply so a client can
        // keep it for the session only instead of persisting it.
        const auto identitySnap = getSnap();
        const bool sourceOrder = identitySnap->usesSourceEpisodes(req.get_param_value("id")) || identitySnap->usesSourceEpisodes(ref);
        const std::string clientTc = req.has_param("imdbId") ? req.get_param_value("imdbId") : std::string();
        std::string tconst, catalogTc;
        bool tconstGuessed = false, catalogGuessed = false;
        if (req.has_param("id")) {
            const auto sp = getSnap();
            const std::string cid = req.get_param_value("id");
            if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
                const json &ts = sp->parsed["titles"];
                if (auto it = ts.find(cid); it != ts.end())
                    catalogTc = tconstForCatalogTitle(tconstResolver, cid, *it, sp->idToRef, &catalogGuessed);
            }
            if (catalogTc.empty() && cid.rfind("imdb_", 0) == 0 && umpgw::isTconst(cid.substr(5))) catalogTc = cid.substr(5);
        }
        if (!catalogTc.empty() && !catalogGuessed) tconst = catalogTc;                          // 1
        if (tconst.empty()) { tconst = tconstResolver.forRef(ref); tconstGuessed = !tconst.empty(); }   // 2
        if (tconst.empty() && umpgw::isTconst(clientTc)) tconst = clientTc;                     // 3
        if (tconst.empty() && !catalogTc.empty()) { tconst = catalogTc; tconstGuessed = true; } // 4
        // Start the metadata fetch BEFORE the umedia browse below, so the two network waits overlap:
        // the browse alone takes 0.5–2.5 s, and the relay usually answers inside it.
        const auto metaT0 = std::chrono::steady_clock::now();
        std::shared_future<umpgw::EpisodeMetaStore::Outcome> metaPending;
        if (!sourceOrder && !tconst.empty() && epMeta.needs(tconst, wantSeason)) metaPending = epMeta.ensureAsync(tconst, wantSeason);
        auto top = umedia->browse(ref);
        if (!top) { sendError(res, "umedia browse failed", 502); return; }
        std::vector<const ump::SearchResult *> seasonNodes;
        bool hasFlat = false;
        for (const auto &c : *top) {
            if (c.isPlayable) hasFlat = true;
            else if (c.isBrowsable && c.sourceRef.find("season=") != std::string::npos) seasonNodes.push_back(&c);
        }
        // A flat playable list that is really one film's quality/release variants (see
        // looksLikeQualityVariants) is a movie, not a 1-season serial — report it the same way every
        // other movie shape in this codebase does (seasons=0, no episode list) instead of fabricating
        // a fake multi-"episode" season out of what /api/streams now resolves to a single offer.
        if (hasFlat && seasonNodes.empty() && looksLikeQualityVariants(*top)) {
            sendJson(res, json{{"seasons", 0}, {"episodes", json::array()}});
            return;
        }
        const int seasonCount = !seasonNodes.empty() ? static_cast<int>(seasonNodes.size()) : (hasFlat ? 1 : 0);
        auto extractEpisodes = [&](const std::vector<ump::SearchResult> &chans) {
            json arr = json::array(); int en = 0;
            // Collapse adjacent quality-variant duplicate runs (see collapseQualityVariantRuns) before
            // the number-parsing passes below, so a re-uploaded/alternate-encode sibling never shows up
            // as its own fake episode entry — same hardening the flat/top-level shape already gets from
            // looksLikeQualityVariants above, scoped safely for a season that mixes real episodes with a
            // duplicate run instead of requiring the WHOLE list to match.
            std::vector<const ump::SearchResult *> playable;
            for (const auto &ep : chans) if (ep.isPlayable) playable.push_back(&ep);
            playable = collapseQualityVariantRuns(playable);
            std::vector<int> foundNums;   // every leadingNum() an explicit title owns, pre-scanned
            for (const auto *ep : playable)
                if (const auto [p, found] = leadingNum(ep->rawTitle); found) foundNums.push_back(p);
            // See looksLikeConstantMisread: a value repeated across (almost) every episode is the
            // show's own digit-leading title bleeding through, not a real per-episode number.
            const bool constantMisread = looksLikeConstantMisread(foundNums);
            std::unordered_set<int> claimedEpNums;
            if (!constantMisread) for (int v : foundNums) claimedEpNums.insert(v);
            std::unordered_set<int> usedEpNums;
            for (const auto *ep : playable) {
                if (en >= kMaxEpisodesPerSeason) break;
                const auto [parsed, found] = leadingNum(ep->rawTitle);
                const int num = (found && !constantMisread) ? parsed : nextFreeEpisodeNum(en + 1, claimedEpNums, usedEpNums);
                usedEpNums.insert(num);
                json e;
                e["n"] = num;
                e["title"] = ep->rawTitle;
                e["dur"] = ep->runtimeMin ? (std::to_string(*ep->runtimeMin) + " мин") : std::string();
                e["watched"] = false; e["current"] = false; e["progress"] = 0.0;
                e["ga"] = (100 + en * 16) % 360;
                if (ep->posterUrl) {                          // resolve __IMGHOST__ to this gateway
                    std::string ps = proxiedPoster(*ep->posterUrl);
                    if (size_t p = ps.find("__IMGHOST__"); p != std::string::npos && !imghost.empty()) ps.replace(p, 11, imghost);
                    e["poster"] = std::move(ps);
                }
                arr.push_back(std::move(e)); ++en;
            }
            return arr;
        };
        // A requested season beyond the real season count must be a clean 404, not a silent clamp to
        // the last real season's episodes (which would list episodes under the wrong season number,
        // none of which can actually play there — /api/streams already 404s for that same (season,
        // episode) via UmediaAdapter::getOffers, see its explicit "never clamp" comment ~line 329).
        if (!seasonNodes.empty() && wantSeason > static_cast<int>(seasonNodes.size())) {
            sendError(res, "season out of range", 404); return;
        }
        json eps = json::array();
        if (!seasonNodes.empty()) {
            // Match the season node by its parsed season number (seasonLabelNumber handles both the
            // real word-prefixed "Сезон 01"/"Season 01" umedia form and digit-leading synthetic
            // titles), same hardening as UmediaAdapter::getOffers's season-descent branch — only fall
            // back to positional indexing when nothing actually parsed a number, so a gap in umedia's
            // own season listing (see seasonLabelNumber's comment) never serves the wrong season's
            // episodes under this season's label.
            const ump::SearchResult *seasonNode = nullptr;
            for (const auto *c : seasonNodes)
                if (seasonLabelNumber(c->rawTitle) == wantSeason) { seasonNode = c; break; }
            if (!seasonNode) {
                const int idx = wantSeason - 1;
                if (static_cast<size_t>(idx) < seasonNodes.size()) seasonNode = seasonNodes[idx];
            }
            if (seasonNode) {
                if (auto s = umedia->browse(seasonNode->sourceRef)) eps = extractEpisodes(*s);
            }
        } else if (hasFlat) {
            eps = extractEpisodes(*top);
        }
        // RU episode names + still frames. Wait for the season asked about (whatever is left of the
        // budget after the browse), queue the rest of the series in the background so a season switch
        // finds it ready, and hand the tconst back — a client that stores it asks with it next time.
        json out{{"seasons", seasonCount}};
        if (sourceOrder) out["sourceEpisodeOrder"] = true;
        if (!sourceOrder && !tconst.empty()) {
            int maxEp = 0;
            for (const auto &e : eps) if (e.is_object()) maxEp = std::max(maxEp, e.value("n", 0));
            const int spent = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - metaT0).count());
            const int left = std::max(0, epMetaBudgetMs - spent);
            if (metaPending.valid()) umpgw::EpisodeMetaStore::wait(metaPending, left);
            else if (maxEp > 0 && epMeta.needs(tconst, wantSeason, maxEp)) epMeta.ensure(tconst, wantSeason, left, maxEp);
            if (!eps.empty()) {
                const bool hasNext = wantSeason < seasonCount;
                if (hasNext) epMeta.ensureAsync(tconst, wantSeason + 1);
                warmSeriesArt(tconst, wantSeason, hasNext);
                epMeta.ensureAsync(tconst, 0);
            }
            overlayEpisodeMeta(eps, tconst, wantSeason, imghost, epMeta);
            out["imdbId"] = tconst;
            if (tconstGuessed) out["imdbIdSource"] = "resolver";
        }
        out["episodes"] = std::move(eps);
        sendJson(res, out);
    });

    // Read-only view of the episode store for ONE series: which tconst a ref / catalog id / imdbId
    // resolves to and what the store holds for a season (seed + runtime cache merged). Never fetches —
    // it is the "why does this title page show no frames?" probe, and what the verification of the
    // store measures coverage with (`/api/umedia/series` would also browse umedia for every title).
    server.Get("/api/episode-meta", [&](const httplib::Request &req, httplib::Response &res) {
        const auto snapshot = getSnap();
        if (snapshot->usesSourceEpisodes(req.get_param_value("id")) || snapshot->usesSourceEpisodes(req.get_param_value("ref"))) {
            sendJson(res, {{"via","source"},{"episodes",json::array()},{"wouldFetch",false}});
            return;
        }
        std::string tconst = req.has_param("imdbId") ? req.get_param_value("imdbId") : std::string();
        std::string via = "imdbId";
        if (!umpgw::isTconst(tconst)) tconst.clear();
        if (tconst.empty() && req.has_param("id")) {
            const auto sp = getSnap();
            const std::string cid = req.get_param_value("id");
            if (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object()) {
                const json &ts = sp->parsed["titles"];
                if (auto it = ts.find(cid); it != ts.end())
                    tconst = tconstForCatalogTitle(tconstResolver, cid, *it, sp->idToRef);
            }
            via = "id";
        }
        if (tconst.empty() && req.has_param("ref")) { tconst = tconstResolver.forRef(req.get_param_value("ref")); via = "ref"; }
        if (tconst.empty()) { sendError(res, "no tconst for that imdbId/id/ref", 404); return; }
        int season = 1;
        if (req.has_param("season")) { try { season = std::stoi(req.get_param_value("season")); } catch (...) {} }
        const std::string host = req.get_header_value("Host");
        json eps = epMeta.season(tconst, season);
        for (auto &e : eps) {
            std::string st = e.value("still", std::string());
            if (st.empty()) continue;
            st = proxiedPoster(st);
            if (!host.empty())
                if (auto at = st.find("__IMGHOST__"); at != std::string::npos) st.replace(at, 11, "http://" + host);
            e["still"] = std::move(st);
        }
        sendJson(res, json{{"imdbId", tconst}, {"via", via}, {"tmdbId", epMeta.tmdbIdOf(tconst)},
                           {"season", season}, {"episodes", eps},
                           {"wouldFetch", epMeta.needs(tconst, season)}});
    });

    server.Get("/api/umedia/search", [&](const httplib::Request &req, httplib::Response &res) {
        if (!req.has_param("q")) { sendError(res, "missing query param: q", 400); return; }
        auto results = umedia->search(req.get_param_value("q"), {});
        if (!results) { sendError(res, "umedia search failed", 502); return; }
        sendJson(res, toJsonArray(*results));
    });

    // Instant LOCAL fuzzy search over the full crawled series index (typo/ё/ъ-tolerant via
    // normForSearch). Same result shape as /api/umedia/search, so the client parses it identically.
    // Falls back to the live Umedia search while the index is still cold-building.
    server.Get("/api/umedia/lookup", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string q = req.has_param("q") ? req.get_param_value("q") : std::string();
        const auto idx = seriesIdxNow();
        if (idx->v.empty()) {   // index not built yet → one live query so search still works on a cold start
            auto results = umedia->search(q, {});
            sendJson(res, results ? toJsonArray(*results) : json::array());
            return;
        }
        const std::string nq = lookupNorm(q);
        json out = json::array();
        if (nq.size() >= 2) {
            std::vector<std::string> toks;
            { std::istringstream ss(nq); std::string t; while (ss >> t) toks.push_back(t); }
            for (const auto &en : idx->v) {
                bool m = en.norm.find(nq) != std::string::npos;
                if (!m) { m = true; for (const auto &t : toks) if (en.norm.find(t) == std::string::npos) { m = false; break; } }
                if (m) { out.push_back(en.obj()); if (out.size() >= 120) break; }
            }
        }
        sendJson(res, out);
    });

    // Instant LOCAL fuzzy search over the FULL IMDb series catalogue (~59k, RU + original titles,
    // typo/ё/ъ-tolerant). Ranked by IMDb vote count (the index is pre-sorted) so the most relevant
    // shows surface first. Each hit is cross-referenced against the umedia crawl: a match there is
    // returned with a directly-playable umedia ref + its poster; everything else comes back as a
    // discovery card (imdb: ref, playable=false) the client renders with a TMDB-backfilled poster
    // and the IMDb rating. This is what the in-app search box calls so the user can find ANY series.
    server.Get("/api/imdb/lookup", [&](const httplib::Request &req, httplib::Response &res) {
        // Kids mode: the TV searches the kids catalog it already holds; the IMDb index and the provider's
        // crawl would offer a child every title there is.
        if (kidsCapFor(req)) { sendJson(res, json::array()); return; }
        std::string q = req.has_param("q") ? req.get_param_value("q") : std::string();
        static const std::regex yearSuffix(R"(\s+\(([0-9]{4})\)\s*$)");
        std::smatch suffix;
        int year = 0;
        if (std::regex_search(q, suffix, yearSuffix) && suffix.position() > 0) {
            year = std::stoi(suffix[1].str());
            q.resize(static_cast<size_t>(suffix.position()));
        }
        const auto yearMatches = [year](int candidate) { return !year || candidate == year; };
        const std::string nq = lookupNorm(q);
        // Proxied umedia posters come back as "__IMGHOST__/api/img?u=…"; point that placeholder at this
        // gateway (the host the client reached us on), exactly like /api/catalog does — otherwise the
        // client gets a literal "__IMGHOST__/…" URL and the cover never loads.
        const std::string host = req.get_header_value("Host");
        const std::string imghost = host.empty() ? std::string() : ("http://" + host);
        auto pointPosterHere = [&](json &o) {
            if (auto pp = o.find("poster"); pp != o.end() && pp->is_string()) {
                std::string ps = pp->get<std::string>();
                if (size_t h = ps.find("__IMGHOST__"); h != std::string::npos && !imghost.empty())
                    ps.replace(h, 11, imghost);
                *pp = std::move(ps);
            }
        };
        json out = json::array();
        if (nq.size() < 2) { sendJson(res, out); return; }
        std::vector<std::string> toks;
        { std::istringstream ss(nq); std::string t; while (ss >> t) toks.push_back(t); }
        // Whole normalized query as a substring, else every token somewhere (reordered/partial words).
        auto normMatches = [&](std::string_view norm) {
            if (norm.find(nq) != std::string::npos) return true;
            for (const auto &t : toks) if (norm.find(t) == std::string::npos) return false;
            return true;
        };
        // Umedia crawl-index entries matching the query, minus `skip` (refs already handed out), as
        // plain playable hits (umedia poster, no rating/tconst). Two callers: the whole answer on a
        // machine without the IMDb index, and the tail of the answer with it.
        const auto idx = seriesIdxNow();   // one immutable snapshot for the whole answer
        auto appendUmediaHits = [&](const std::unordered_set<std::string> &skip) {
            for (const auto &en : idx->v) {
                if (out.size() >= 120) break;
                if (!yearMatches(en.year) || !normMatches(en.norm)) continue;
                const std::string &uref = en.ref;
                if (uref.empty() || skip.count(uref)) continue;
                json o = en.obj();   // {title, origTitle, year, genres, country, poster, ref, browsable}
                pointPosterHere(o);
                o["browsable"] = true;
                o["playable"]  = true;   // a crawled umedia series is navigable→playable, not a dimmed discovery card
                out.push_back(std::move(o));
            }
        };
        // The indexed lookup only covers series. If the TV has no catalog or index hits, look
        // for a film on umedia itself. The same XML cache serves search, browse and playback.
        auto appendLiveMovies = [&] {
            if (!out.empty() || !filmMatchOn || nq.size() < 3 || q.size() > 160) return;
            // An unindexed film has no age rating for the gateway to check.
            if (std::min(parentalCap(), profileCapFor(req)) < std::numeric_limits<int>::max()) return;
            const auto snapshot = getSnap();
            const auto *lookupCatalog = snapshot->searchCat();
            if (lookupCatalog->loaded() && !lookupCatalog->search(q).empty()) return;
            auto hits = umedia->search(q, {});
            if (!hits) return;
            // The provider may list sequels before the exact title. Spend the limited browse
            // budget on the requested film first, then consider partial matches.
            std::stable_partition(hits->begin(), hits->end(), [&](const ump::SearchResult &hit) {
                return yearMatches(hit.year.value_or(0)) &&
                       (lookupNorm(hit.rawTitle) == nq || (hit.origTitle && lookupNorm(*hit.origTitle) == nq));
            });
            int browseBudget = 3;
            for (const auto &hit : *hits) {
                if (out.size() >= 8) break;
                if (!yearMatches(hit.year.value_or(0)) || hit.rawTitle.empty() || hit.sourceRef.empty() ||
                    !(normMatches(lookupNorm(hit.rawTitle)) ||
                      (hit.origTitle && normMatches(lookupNorm(*hit.origTitle))))) continue;
                if (hit.isBrowsable) {
                    // Umedia gives movies and series the same kind of search node. A film node
                    // contains only playable versions of that film, with no episode folders.
                    if (browseBudget == 0) continue;
                    --browseBudget;
                    const auto children = umedia->browse(hit.sourceRef);
                    const auto title = umpgw::umediaMatchKey(hit.rawTitle);
                    const auto orig = umpgw::umediaMatchKey(hit.origTitle.value_or(std::string()));
                    if (!children || children->empty() || !std::all_of(children->begin(), children->end(),
                        [&](const ump::SearchResult &child) {
                            return child.isPlayable && !child.isBrowsable &&
                                   (umpgw::umediaMatchKey(child.rawTitle) == title ||
                                    (!orig.empty() && child.origTitle && umpgw::umediaMatchKey(*child.origTitle) == orig));
                        })) continue;
                } else if (!hit.isPlayable) continue;
                json movie = toJson(hit);
                movie["browsable"] = false;
                movie["playable"] = true;
                if (hit.posterUrl) movie["poster"] = proxiedPoster(*hit.posterUrl);
                pointPosterHere(movie);
                out.push_back(std::move(movie));
            }
        };
        // Fallback for machines WITHOUT the full-IMDb series index (data/series_index.json absent, so
        // imdbSeriesIdx is empty). The in-app search box calls THIS endpoint; without a fallback it would
        // always come back empty here and the user finds nothing. Serve the umedia crawl index instead
        // (the same ~4.8k-series set /api/umedia/lookup uses): every hit is a real, playable umedia
        // series WITH a poster, so a query like "Сверхъестественное" resolves and its cover loads. When
        // the IMDb index IS present we keep the richer full-catalogue path below untouched.
        if (imdbSeriesIdx.empty()) {
            appendUmediaHits({});
            appendLiveMovies();
            sendJson(res, out);
            return;
        }
        std::unordered_set<std::string> usedUmediaRefs;   // dedupe: many same-named IMDb series collapse
                                                          // onto one umedia entry — keep the top-voted only

        // umedia playability cross-ref: title/orig norm -> ALL same-named umedia entries (one RU name
        // can cover both a cartoon and its live-action remake — the year picks the right one below).
        // Built once per crawl (SeriesIdxSnap::byTitle); the pointers below point into `idx`, which this
        // answer holds, so a crawl swapping the index meanwhile cannot leave them dangling.
        const auto &umByNorm = idx->byTitle;
        // One-line pulse in the log: an empty map here with a non-empty index is exactly the failure
        // mode that silently killed playability flags — make it visible instead of diagnosable-by-guess.
        std::cout << "imdb-lookup: q=\"" << q << "\" umByNorm=" << umByNorm.size() << std::endl;

        for (size_t row = 0; row < imdbSeriesIdx.size(); ++row) {
            const umpgw::ImdbSeriesView e = imdbSeriesIdx.at(row);
            if (!yearMatches(e.year) || !normMatches(e.norm)) continue;
            json o;
            o["title"] = std::string(e.title);
            if (!e.orig.empty()) o["origTitle"] = std::string(e.orig);
            o["year"]   = e.year;
            o["imdbId"] = std::string(e.tconst);
            o["rating"] = e.rating;
            if (!e.genres.empty()) o["genres"] = std::string(e.genres);
            o["browsable"] = true;                      // a series → the client shows seasons
            // Year-compatible umedia entry only: a same-named entry from a different year is a
            // remake/adaptation — handing the 2005 cartoon's search hit the 2024 live action's ref
            // opened the wrong show under the cartoon's rating/genres.
            auto pickUm = [&](const std::string &key) -> const SeriesIdxEntry * {
                auto uit = umByNorm.find(key);
                if (uit == umByNorm.end()) return nullptr;
                for (const uint32_t r : uit->second) {
                    const SeriesIdxEntry &c = idx->v[r];
                    const int uy = c.year;
                    if (!uy || !e.year || std::abs(uy - e.year) <= 1) return &c;
                }
                return nullptr;
            };
            const SeriesIdxEntry *um = pickUm(lookupNorm(std::string(e.title)));
            if (!um && !e.orig.empty()) um = pickUm(lookupNorm(std::string(e.orig)));
            if (um) {                                   // also on umedia → directly playable
                std::string uref = um->ref;
                if (!uref.empty() && !usedUmediaRefs.insert(uref).second)
                    continue;                           // this umedia series already shown (higher-voted) → skip
                o["ref"] = std::move(uref);
                o["playable"] = true;
                if (const json uo = um->obj(); uo.contains("poster")) { o["poster"] = uo.at("poster"); pointPosterHere(o); }
            } else {                                    // IMDb-only → discovery card (TMDB poster backfill)
                o["ref"] = "imdb:" + std::string(e.tconst);
                o["playable"] = false;
            }
            out.push_back(std::move(o));
            if (out.size() >= 120) break;
        }
        // Then whatever the provider carries under this name that the IMDb pass could not claim. The
        // loop above only ever hands out a umedia ref it managed to cross-reference, so a series
        // umedia HAS but files under another Russian title or year than IMDb («Клан Сопрано», 2003
        // on umedia — «Сопрано», 1999 on IMDb: title and year both miss) was either not found at all
        // or shown as a dimmed «нет источника» card while being one click from playing. Appended
        // after the ranked IMDb hits, so the popular answer still comes first.
        appendUmediaHits(usedUmediaRefs);
        appendLiveMovies();
        sendJson(res, out);
    });

    // ---- cached image proxy: fetch a poster once, keep it on disk, serve from cache thereafter ---
    // One poster: serve it from the on-disk cache, else fetch it upstream and cache it. Shared by
    // /api/img and the prewarm pass below so the SSRF guard, the is-it-really-an-image check and the
    // atomic cache write can never drift apart between the two.
    //   returns: 0 ok (body+mime set) | 400 bad scheme | 403 host refused | 404 absent | 503 retryable
    // The relay's image route is skipped for a minute after it fails at the transport level, so a dead
    // VPS costs the prewarm (sequential, hundreds of covers) one connect timeout, not one per cover.
    std::atomic<long long> relayImgDownUntil{0};
    // A cover no host had is not asked for again for ten minutes, and identical first-time misses share
    // one fetch (perf audit 03.11.2026, P10): each miss walked up to three hosts with 30 s timeouts inside
    // the handler, again for every card and every prewarm pass that showed the same dead cover.
    std::mutex imgMissMu;
    std::map<std::string, long long> imgMiss;                          // url -> when no host had it
    std::map<std::string, std::shared_ptr<std::mutex>> imgInflight;   // url -> the fetch in progress
    auto imgFetchCached = [&](const std::string &u, std::string &body, std::string &mime) -> int {
        // SSRF guard: only http(s), and never a private/loopback IP literal unless it's a configured
        // source host (a poster on the user's own Jellyfin/Plex/… is fine; an arbitrary internal IP is not).
        if (u.rfind("http://", 0) != 0 && u.rfind("https://", 0) != 0) return 400;
        const std::string uHost = hostOf(u);              // for the private-literal test
        const std::string uHostPort = hostPortOf(u);      // for the allow-list, which is port-scoped
        if (uHost.empty() || uHostPort.empty()
            || (isPrivateHostLiteral(uHost) && !imgAllowHosts.count(uHostPort))) return 403;
        const std::string fname = imgCacheDir + "/" + std::to_string(hashStr(u)) + ".img";
        if (readWholeFile(fname, body)) {                         // cache hit
            mime = imageMimeOf(body);
            if (!mime.empty()) return 0;
            // A pre-existing entry that isn't an image: written by an older build that cached whatever
            // a 200 carried. Drop it and re-fetch rather than serving that page as a cover forever.
            std::error_code rec; std::filesystem::remove(fname, rec);
            body.clear();
        }
        auto recentlyMissing = [&] {
            std::lock_guard<std::mutex> lk(imgMissMu);
            auto it = imgMiss.find(u);
            if (it == imgMiss.end()) return false;
            if (nowMs() - it->second < 10 * 60 * 1000) return true;
            imgMiss.erase(it);
            return false;
        };
        if (recentlyMissing()) return 404;
        std::shared_ptr<std::mutex> one;
        {
            std::lock_guard<std::mutex> lk(imgMissMu);
            auto &w = imgInflight[u];
            if (!w) w = std::make_shared<std::mutex>();
            one = w;
        }
        struct InflightDone {   // drops the url's entry once nobody waits on it (declared before the lock: runs after it)
            std::mutex &mu; std::map<std::string, std::shared_ptr<std::mutex>> &m; const std::string &key;
            std::shared_ptr<std::mutex> &one;
            ~InflightDone() {
                std::lock_guard<std::mutex> lk(mu);
                if (auto it = m.find(key); it != m.end() && it->second == one && one.use_count() <= 2) m.erase(it);
            }
        } inflightDone{imgMissMu, imgInflight, u, one};
        std::unique_lock<std::mutex> oneLk(*one);
        // Whoever held the lock before us may have just fetched it, or found that nobody has it.
        if (readWholeFile(fname, body)) {
            mime = imageMimeOf(body);
            if (!mime.empty()) return 0;
            body.clear();
        }
        if (recentlyMissing()) return 404;
        // WHERE to fetch it from (server/EpisodeMeta.h imageFetchLegs). A TMDB image — every episode
        // still, and the chart covers of data/poster_map.json — tries the TMDB relay first, then TMDB's
        // own CDN over plain http, then the imagetmdb.com mirror, whichever of the two hosts the url
        // names; anything else is fetched as before (https downgraded: this client has no TLS). The
        // cache key stays `u`, the canonical url, so every cover cached before the relay existed is
        // still a hit and the relay's token never reaches a file name or a client.
        const bool relayImgOk = !tmdbRelay.empty() && nowMs() >= relayImgDownUntil.load();
        const auto legs = umpgw::imageFetchLegs(u, relayImgOk ? tmdbRelay : std::string());
        if (legs.empty()) return 404;
        const bool usesRelay = uHost == "image.tmdb.org" || uHost == "imagetmdb.com" || uHost == "www.imagetmdb.com";
        bool missing = !usesRelay || tmdbRelay.empty() || relayImgOk;
        std::string got;
        for (const auto &leg : legs) {
            ump::IHttpClient &http = leg.relay ? static_cast<ump::IHttpClient &>(relayHttp)
                                               : static_cast<ump::IHttpClient &>(httpClient);
            ump::HttpHeaders hdrs{{"User-Agent", "Mozilla/5.0"}};
            if (!leg.relay) hdrs["Referer"] = "http://umedia.click/";
            auto resp = http.get(leg.url, hdrs);
            if (resp && (resp->status == 404 || resp->status == 410)) continue;
            missing = false;
            if (!resp || resp->status >= 500 || resp->status == 429) {
                if (leg.relay) relayImgDownUntil.store(nowMs() + 60000);
                continue;
            }
            if (resp->status < 200 || resp->status >= 300 || resp->body.empty()) continue;
            // Only cache something that IS an image. Upstreams answer a dead/blocked poster with a 200 +
            // an HTML error/captcha page surprisingly often; without this check that page got written as
            // a .img and served as image/jpeg FOREVER — the cache never expires, so a single bad moment
            // broke that cover permanently, and no rebuild could heal it. Sniffing the magic bytes
            // (rather than trusting Content-Type) also lets us answer with the true type instead of a
            // blanket jpeg — and move on to the next host instead of giving up.
            const std::string m = imageMimeOf(resp->body);
            if (m.empty()) continue;
            got = std::move(resp->body);
            mime = m;
            break;
        }
        if (got.empty()) {                                        // no host had it: don't poison the cache
            // A timeout, rate limit or bad payload from any leg is not a definitive miss.
            if (!missing) return 503;
            std::lock_guard<std::mutex> lk(imgMissMu);
            if (imgMiss.size() > 20000) imgMiss.clear();
            imgMiss[u] = nowMs();
            return 404;
        }
        // Atomic write (temp + rename): two concurrent first-time misses for the same poster must not
        // interleave into a truncated .img that a reader then serves verbatim. The temp name must be
        // unique per CALL to get that — hashing the url wouldn't be (the prewarm and a client handler
        // race on exactly the same urls), so use a counter.
        {
            static std::atomic<uint64_t> seq{0};
            const std::string tmp = fname + ".tmp" + std::to_string(seq.fetch_add(1));
            // Verify the write landed before publishing it. A short write (full volume) still leaves a
            // renameable file, and imageMimeOf only inspects the first bytes — so a truncated cover
            // would sniff as a valid jpeg and be served from the never-expiring cache forever.
            std::ofstream of(tmp, std::ios::binary);
            of.write(got.data(), static_cast<std::streamsize>(got.size()));
            of.close();
            std::error_code rec;
            if (of.good()) std::filesystem::rename(tmp, fname, rec);
            if (!of.good() || rec) std::filesystem::remove(tmp, rec);   // serve it, just don't cache it
        }
        body = std::move(got);
        return 0;
    };

    // The covers served last, in memory (perf 03.11.2026, G4): a shelf asks for the same few dozen covers
    // from every device and every cleared client cache, and each disk hit was an open + read + close of the
    // .img (plus the copy into the answer). A cover remembered here went through every check of
    // imgFetchCached when it was first served (scheme, host, a real image), so a hit answers at once, from
    // the view. What is remembered is the cache FILE, mapped (FileServe.h MappedFile): its pages are the
    // file cache's, not a private copy on the heap (perf 03.11.2026, G8 — the 4 MB of copies were this
    // process's). Bounded: 8 MB of views, newest first; the disk cache stays the store, and a cover that
    // is not on disk (its write failed) is not remembered.
    struct ImgMemo {
        const size_t kBudget = size_t(8) << 20;
        std::mutex mu;
        struct Item { std::string url; std::shared_ptr<const umpgw::MappedFile> file; std::string mime; };
        std::list<Item> lru;
        std::unordered_map<std::string, std::list<Item>::iterator> byUrl;
        size_t bytes = 0;
        bool get(const std::string &u, std::shared_ptr<const umpgw::MappedFile> &file, std::string &mime) {
            std::lock_guard<std::mutex> lk(mu);
            auto it = byUrl.find(u);
            if (it == byUrl.end()) return false;
            lru.splice(lru.begin(), lru, it->second);
            file = it->second->file;
            mime = it->second->mime;
            return true;
        }
        void put(const std::string &u, std::shared_ptr<const umpgw::MappedFile> file, const std::string &mime) {
            std::lock_guard<std::mutex> lk(mu);
            if (byUrl.count(u)) return;
            bytes += file->size();
            lru.push_front(Item{u, std::move(file), mime});
            byUrl[u] = lru.begin();
            while (bytes > kBudget && !lru.empty()) {
                bytes -= lru.back().file->size();
                byUrl.erase(lru.back().url);
                lru.pop_back();
            }
        }
    };
    static ImgMemo imgMemo;
    server.Get("/api/img", [&](const httplib::Request &req, httplib::Response &res) {
        if (!req.has_param("u")) { sendError(res, "missing query param: u", 400); return; }
        const std::string u = req.get_param_value("u");          // original poster URL
        std::shared_ptr<const umpgw::MappedFile> mapped;
        std::string mime;
        if (imgMemo.get(u, mapped, mime)) {
            applyCors(res);
            res.set_header("Cache-Control", "max-age=2592000");
            // Straight out of the view (no copy into the answer); Range works as on a body.
            res.set_content_provider(mapped->size(), mime, [mapped](size_t offset, size_t length, httplib::DataSink &sink) {
                return sink.write(mapped->data() + offset, length);
            });
            return;
        }
        std::string body;
        switch (imgFetchCached(u, body, mime)) {
            case 400: sendError(res, "unsupported scheme", 400); return;
            case 403: sendError(res, "host not allowed", 403); return;
            case 404: res.set_header("Cache-Control", "no-store"); res.status = 404; return;
            case 503: res.set_header("Cache-Control", "no-store"); res.status = 503; return;
            default: break;
        }
        applyCors(res);
        res.set_header("Cache-Control", "max-age=2592000");
        // The cache file now holds these very bytes (imgFetchCached's name for it): mapped for the next asks.
        if (body.size() <= imgMemo.kBudget / 16) {   // a giant image is not worth the room
            const std::string fname = imgCacheDir + "/" + std::to_string(hashStr(u)) + ".img";
            auto m = umpgw::MappedFile::open(fname, body.size());
            if (m && std::memcmp(m->data(), body.data(), body.size()) == 0) imgMemo.put(u, std::move(m), mime);
        }
        res.set_content(std::move(body), mime);
    });

    // ---- poster prewarm -----------------------------------------------------
    // The image cache only ever filled for covers the user had ALREADY SCROLLED PAST, so opening a
    // shelf for the first time still went out to umedia/imagetmdb per cover — and rendered nothing
    // when they were slow or unreachable. Pull every cover the live catalog references that isn't on
    // disk yet, in the background, so the whole wall renders from this PC (and keeps rendering with
    // the internet off). Runs in passes: the first warms the cached catalog's covers, a later one
    // picks up whatever the background rebuild added; it stops once a pass finds nothing new.
    // UMP_IMG_PREWARM=0 disables it.
    // ---- "Продолжить" prefetch ------------------------------------------------------------------
    // The play-time look-ahead prepares the episode AFTER the one playing, which leaves exactly one hole:
    // the episode you START on. The home screen already knows what those are — every unfinished card in
    // the continue row is an episode the user has, by definition, decided to come back to. Preparing the
    // top few means a resume lands on a copy on this PC rather than on the CDN. WHAT gets prepared follows
    // the engine of the latest LAN device — the television — else of the latest caller of any kind
    // (CachePolicy.h, EngineTracker): for ExoPlayer the
    // original file into the raw cache, any container; for libVLC/old APKs an H.264 conversion of an
    // .avi rip (measured: six `Decoder stuck` freezes per episode from the CDN against zero from a
    // prepared copy).
    // Deliberately small and lazy: N cards, only sources that need it, never below the free-space floor,
    // and it asks the manager first so a copy that already exists costs nothing.
    // UMP_CONTINUE_FIRST_SEC (default 45): delay before the first pass — tests and checks shorten it.
    std::atomic<bool> resumePrepStop{false};
    std::mutex resumePrepMu;
    std::condition_variable resumePrepCv;
    std::thread resumePrepThread;
    const bool converterOn = !prepareScript.empty() && !pythonExe.empty();
    const int continueFirstSec = std::max(0, prepEnvInt("UMP_CONTINUE_FIRST_SEC", 45));
    std::vector<json> interruptedCopies;
    if (rawCacheOn) {
        for (const auto &row : rawCache.list()) {
            if (row.at("status") == "error" && row.at("lastError") == "interrupted" && row.at("source") == "umedia")
                interruptedCopies.push_back(row);
        }
        std::stable_sort(interruptedCopies.begin(), interruptedCopies.end(), [](const json &a, const json &b) {
            return a.at("bytes").get<long long>() > b.at("bytes").get<long long>();
        });
    }
    if ((prepareContinue > 0 && (converterOn || rawCacheOn)) || !interruptedCopies.empty()) {
        resumePrepThread = std::thread([&] {
            const httplib::Request noReq;      // background job: no &src=, so the title's best offer wins
            bool first = true;
            while (!resumePrepStop.load()) {
                {   // Let the catalog and the first playback settle, then sweep every half hour.
                    std::unique_lock<std::mutex> lk(resumePrepMu);
                    resumePrepCv.wait_for(lk, std::chrono::seconds(first ? continueFirstSec : 45),
                                          [&] { return resumePrepStop.load(); });
                    first = false;
                }
                if (resumePrepStop.load()) break;
                // Rebuild the interrupted queue from episode IDs and fresh provider offers. The
                // provider URL and credentials never need to be persisted with a partial file.
                bool retryLater = false;
                std::erase_if(interruptedCopies, [&](const json &row) {
                    if (retryLater || resumePrepStop.load() || g_shuttingDown) return false;
                    const auto free = rawCache.freeBytes();
                    if (free > 0 && free < preparedFloor) { retryLater = true; return false; }
                    const std::string key = row.at("key"), id = row.at("id");
                    if (rawCache.statusOf(key) != "error" || blockedFor(noReq, id)) return true;
                    const int season = row.at("s"), episode = row.at("e");
                    const Resolved offer = doResolve(id, season, episode);
                    if (!offer.ok) {
                        if (offer.status == 404) return true;
                        retryLater = true;
                        return offer.status == 401 || offer.status == 403;
                    }
                    if (offer.source == "umedia") queueRawCopy(key, id, season, episode, offer, "after gateway restart");
                    return true;
                });
                if (prepareContinue == 0 && interruptedCopies.empty()) break;
                const bool raw = lastEngine.last() == umpgw::PlayerEngine::Exo;
                const bool can = raw ? rawCacheOn : converterOn;
                if (!can || (prepared.freeBytes() > 0 && prepared.freeBytes() < preparedFloor)) {
                    std::unique_lock<std::mutex> lk(resumePrepMu);
                    resumePrepCv.wait_for(lk, std::chrono::minutes(30), [&] { return resumePrepStop.load(); });
                    continue;
                }
                // Scan the cards that are actually on the home screen, but bound the WORK, not the
                // scan: a card that is already prepared, or that needs nothing, must not use up the
                // budget and hide the one below it that does.
                constexpr int kResumeScan = 6;
                int scanned = 0, queued = 0;
                for (const auto &p : recentProgress(24, std::string())) {
                    if (resumePrepStop.load() || g_shuttingDown) break;
                    if (queued >= prepareContinue || scanned >= kResumeScan) break;
                    if (p.s <= 0 || p.e <= 0) continue;          // a movie is not a "continue" episode
                    if (p.progress >= 0.95) continue;            // finished: the play-time look-ahead owns it
                    // A half-heard YouTube Music track: nothing to prepare, and resolving it would run yt-dlp
                    // for every such card every half hour (docs/24 — YouTube's bot check counts those runs).
                    if (p.id.rfind("ytm_", 0) == 0) continue;
                    if (titleAgeOf(p.id) > parentalCap()) continue;
                    ++scanned;
                    if (raw) {
                        // Recover a failed look-ahead after connectivity returns, even if nobody starts
                        // the current episode again. Only playback may request a new future episode.
                        for (int offset = 0; offset <= prepareAhead && queued < prepareContinue; ++offset) {
                            if (resumePrepStop.load() || g_shuttingDown ||
                                p.e > std::numeric_limits<int>::max() - offset) break;
                            const int episode = p.e + offset;
                            const auto key = prepKey(p.id, p.s, episode, noReq);
                            const auto st = rawCache.statusOf(key);
                            if (offset > 0 && st != "error") continue;
                            if (st == "queued" || st == "downloading" || !rawCache.doneFile(key).empty() ||
                                rawCache.gaveUp(key)) continue;
                            const Resolved R = doResolve(p.id, p.s, episode);
                            if (!R.ok || R.url.empty() || R.source != "umedia") break;
                            if (queueRawCopy(key, p.id, p.s, episode, R, "from the continue row (exo)")) ++queued;
                        }
                        continue;
                    }
                    const std::string k = prepKey(p.id, p.s, p.e, noReq);
                    const std::string st = prepared.statusOf(k);
                    if (st != "none" && !(st == "error" && prepared.attemptsOf(k) < 3)) continue;
                    Resolved R = doResolve(p.id, p.s, p.e);
                    if (!R.ok || R.url.empty() || !worthPreparing(R.url)) continue;
                    std::string ua, referer;
                    for (const auto &[hk, hv] : R.headers) {
                        if (hk == "User-Agent") ua = hv;
                        else if (hk == "Referer") referer = hv;
                    }
                    if (prepared.request(k, p.id, p.s, p.e, "", R.url, ua, referer)) {
                        ++queued;
                        std::cout << "prepare: queued s" << p.s << "e" << p.e
                                  << " from the continue row" << (st == "error" ? " (retry)" : "") << std::endl;
                    }
                }
                std::unique_lock<std::mutex> lk(resumePrepMu);
                resumePrepCv.wait_for(lk, std::chrono::minutes(30), [&] { return resumePrepStop.load(); });
            }
        });
    }

    // Start with episode stills for opened and recently watched shows, then warm the catalog's art.
    // A single worker shares /api/img's validation, cache keys and in-flight deduplication.
    std::thread prewarmThread;
    if (prewarmOn) {
        prewarmThread = std::thread([&] {
            using Clock = std::chrono::steady_clock;
            std::unordered_map<std::string, Clock::time_point> retryAfter;
            Clock::time_point followUpUntil{};
            while (!prewarmStop.load()) {
                std::deque<std::pair<std::string, int>> seasons;
                {
                    std::unique_lock<std::mutex> lk(prewarmMu);
                    const auto interval = Clock::now() < followUpUntil ? std::chrono::seconds(3) : std::chrono::seconds(20);
                    prewarmCv.wait_for(lk, interval, [&] { return prewarmStop.load() || prewarmRequested; });
                    if (prewarmRequested) followUpUntil = Clock::now() + std::chrono::seconds(15);
                    prewarmRequested = false;
                    seasons = prewarmSeasons;
                }
                if (prewarmStop.load()) break;

                std::vector<std::string> want;
                const auto sp = getSnap();
                const auto titles = sp->parsed.find("titles");
                if (titles != sp->parsed.end() && titles->is_object()) {
                    for (const auto &row : recentProgress(8, {})) {
                        if (row.s <= 0 || sp->usesSourceEpisodes(row.id)) continue;
                        const auto t = titles->find(row.id);
                        std::string tc = t == titles->end() ? std::string()
                            : tconstForCatalogTitle(tconstResolver, row.id, *t, sp->idToRef);
                        if (tc.empty()) tc = tconstResolver.forRef(row.id);
                        if (tc.empty()) tc = progressImdb.get(row.id);
                        if (!umpgw::isTconst(tc)) continue;
                        seasons.emplace_back(tc, row.s);
                        if (t != titles->end() && row.s < t->value("seasons", 0))
                            seasons.emplace_back(tc, row.s + 1);
                    }
                }

                std::unordered_set<std::string> seen;
                auto enqueueArt = [&](const std::string &url) {
                    if (!url.empty() && seen.insert(url).second) want.push_back(url);
                };
                std::set<std::pair<std::string, int>> visited;
                for (const auto &[tc, season] : seasons) {
                    if (!visited.emplace(tc, season).second) continue;
                    epMeta.ensureAsync(tc, season);
                    for (const auto &ep : epMeta.season(tc, season)) enqueueArt(ep.value("still", std::string()));
                }
                if (titles != sp->parsed.end() && titles->is_object()) {
                    constexpr std::string_view prefix = "__IMGHOST__/api/img?u=";
                    for (const auto &t : *titles) {
                        if (!t.is_object()) continue;
                        for (const char *field : {"poster", "backdrop"}) {
                            const std::string v = t.value(field, std::string());
                            if (v.starts_with(prefix)) enqueueArt(urlDecode(v.substr(prefix.size())));
                        }
                    }
                }
                std::erase_if(retryAfter, [&](const auto &entry) { return !seen.count(entry.first); });
                int fetched = 0, failed = 0;
                for (const auto &u : want) {
                    if (prewarmStop.load()) break;
                    {
                        std::lock_guard<std::mutex> lk(prewarmMu);
                        if (prewarmRequested) break;     // put a newly opened show ahead of the catalog
                    }
                    auto retry = retryAfter.find(u);
                    if (retry != retryAfter.end() && Clock::now() < retry->second) continue;
                    const std::string fname = imgCacheDir + "/" + std::to_string(hashStr(u)) + ".img";
                    std::error_code ec;
                    if (std::filesystem::exists(fname, ec)) continue;
                    std::string body, mime;
                    const int outcome = imgFetchCached(u, body, mime);
                    if (outcome == 0) {
                        retryAfter.erase(u);
                        ++fetched;
                    } else {
                        retryAfter[u] = Clock::now() + (outcome == 503 ? std::chrono::minutes(1) : std::chrono::minutes(10));
                        ++failed;
                    }
                }
                if (fetched || failed)
                    std::cout << "Poster prewarm: +" << fetched << " cached, " << failed
                              << " unavailable (of " << want.size() << " referenced)" << std::endl;
            }
        });
    }

    // ---- release search: the owner's own torznab indexers -------------------------------------
    // The releases of a title on the user's indexers (Jackett/Prowlarr), ranked for picking one by hand.
    // Read-only: nothing is added to TorrServer here. It fed the player's «Источник» menu (stream a
    // torrent instead of the title's own source) until 2026-10-23; now it feeds the PC's «Желаемое»
    // screen, where the pick is downloaded onto the HDD (server/Wanted.h).
    // {status, ageMs, items}; status: ok | partial | stale | empty | indexer_down | not_configured.
    auto findReleases = [&](const std::string &q, std::optional<int> year, int wantSeason) -> json {
        auto reply = [](const char *status, const json &items, long long ageMs) {
            return json{{"status", status}, {"ageMs", ageMs}, {"items", items}};
        };
        if (!torr->torznabEnabled()) return reply("not_configured", json::array(), 0);

        // For a series the SEASON has to go into the query itself, not just into the ranking. A bare
        // title search hits the tracker's word index: «Сверхъестественное» returned 50 rows led by an
        // unrelated film, with no season 6 anywhere in them, while «Сверхъестественное S6» returned
        // the actual season-6 thread as the first row. Both searches are kept and merged — the
        // season-specific one first, the broad one behind it — because the season query alone finds
        // nothing for shows whose packs are named some other way.
        std::vector<ump::TorrServerAdapter::Candidate> cands;
        std::set<std::string> seenLinks;
        bool tzDown = false;   // the indexer failed, as opposed to answering "nothing matched"
        auto absorb = [&](const auto &result) {
            if (!result) {
                if (result.error() != ump::SourceError::NotFound)
                    tzDown = true;
                return;
            }
            for (const auto &c : *result)
                if (seenLinks.insert(c.link).second)
                    cands.push_back(c);
        };
        if (wantSeason > 0)
            absorb(torr->searchCandidates(q + " S" + std::to_string(wantSeason), year));
        absorb(torr->searchCandidates(q, year));

        json out = json::array();
        {
            // What a pick needs to be made at all: the RESOLUTION and, for a series, THE RIGHT SEASON.
            // A plain title search returns the tracker's whole word-match haystack — for
            // «Сверхъестественное» that was 50 rows whose top hit was an unrelated film. Seeders alone
            // cannot carry the ordering: this tracker reports 0 for almost every row (49 of 50
            // measured), including the real season packs, so filtering by them hid exactly the
            // releases the user wants. They are ranked, never dropped.
            struct Row { std::string title, link, quality; long long seeders; long long size; int rank;
                         bool season; std::vector<std::string> studios; };
            std::vector<Row> rows;
            // Release names write the season every way imaginable — "S06E01", "S6E1-10" (the real
            // season-6 thread of this very show), "Сезон 6", "6 сезон". Missing the unpadded form
            // was enough to mark the correct pack as "not this season".
            std::vector<std::string> seasonNeedles;
            if (wantSeason > 0) {
                const std::string n = std::to_string(wantSeason);
                char pad[8];
                std::snprintf(pad, sizeof(pad), "s%02d", wantSeason);
                seasonNeedles.push_back(pad);              // s06
                seasonNeedles.push_back("s" + n + "e");    // s6e
                seasonNeedles.push_back("(s" + n + ")");   // (s6)
                seasonNeedles.push_back("сезон " + n);
                seasonNeedles.push_back(n + " сезон");
            }
            for (const auto &c : cands) {
                std::string low = c.title;
                std::transform(low.begin(), low.end(), low.begin(),
                               [](unsigned char ch) { return char(std::tolower(ch)); });
                auto has = [&low](const char *needle) { return low.find(needle) != std::string::npos; };
                std::string quality = "SD";
                int rank = 0;
                if (has("2160p") || has("4k") || has("uhd"))      { quality = "2160p"; rank = 4; }
                else if (has("1080p") || has("1080i"))            { quality = "1080p"; rank = 3; }
                else if (has("720p"))                             { quality = "720p";  rank = 2; }
                else if (has("480p") || has("dvdrip"))            { quality = "480p";  rank = 1; }
                // HDR proper ("HDR", "HDR10", "HDR10+") — not "HDRip", a rip of an HD source that says
                // nothing about range, and not "HDRezka", a studio: "hdr" followed by a letter is a word.
                bool hdr = has("dolby vision") || has("dv ");
                for (size_t at = low.find("hdr"); at != std::string::npos && !hdr; at = low.find("hdr", at + 3))
                    hdr = !(at + 3 < low.size() && std::isalpha(static_cast<unsigned char>(low[at + 3])));
                if (hdr)
                    quality += " HDR";
                bool season = false;
                for (const auto &n : seasonNeedles)
                    if (has(n.c_str())) { season = true; break; }
                // Which DUBS a release carries is the other half of choosing one — separate
                // audio-track releases do not exist on this indexer, so the studio names in the
                // release title are the only way to pick a voice-over at all. Latin names are
                // matched on the lowercased copy; Cyrillic ones on the original, because
                // std::tolower is a no-op on UTF-8 bytes.
                std::vector<std::string> studios;
                for (const char *s : { "lostfilm", "hdrezka", "jaskier", "alexfilm", "newcomers",
                                       "red head sound", "tvshows", "ideafilm", "amedia", "novamedia",
                                       "baibako", "kerob", "flarrow", "sunshine studio" })
                    if (has(s)) studios.push_back(s);
                for (const char *s : { "Кубик в Кубе", "Кураж-Бамбей", "Гоблин", "Дубляж", "дубляж",
                                       "Многоголосый", "Двухголосый", "Профессиональный", "Авторский" })
                    if (c.title.find(s) != std::string::npos) studios.push_back(s);
                // Whole tokens only: "VO" inside "MVO" is not a second voice-over.
                for (const char *s : { "DUB", "MVO", "DVO", "AVO", "VO" }) {
                    const std::string tok = s;
                    for (size_t at = c.title.find(tok); at != std::string::npos; at = c.title.find(tok, at + 1)) {
                        const bool l = at == 0 || !std::isalnum(static_cast<unsigned char>(c.title[at - 1]));
                        const size_t e = at + tok.size();
                        const bool r = e >= c.title.size() || !std::isalnum(static_cast<unsigned char>(c.title[e]));
                        if (l && r) { studios.push_back(tok); break; }
                    }
                }
                rows.push_back({ c.title, c.link, quality, c.seeders, c.sizeBytes, rank, season, studios });
            }
            // The season wanted first (a pack that cannot contain it is never the answer), then
            // picture quality, then seeders as the tie-break.
            std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
                if (a.season != b.season) return a.season;
                if (a.rank != b.rank) return a.rank > b.rank;
                return a.seeders > b.seeders;
            });
            for (const auto &r : rows) {
                out.push_back(json{{"title", r.title}, {"link", r.link}, {"quality", r.quality},
                                   {"seeders", r.seeders}, {"sizeBytes", r.size}, {"season", r.season},
                                   {"studios", r.studios}});
                if (out.size() >= 20) break;
            }
        }
        // Last good answer per query, so a dead indexer costs freshness instead of the whole list.
        // No TTL: a list from an hour ago is still a list, and the alternative is an empty menu.
        static std::mutex tzCacheMu;
        static std::map<std::string, std::pair<long long, json>> tzCache;
        const std::string cacheKey = q + "|" + std::to_string(wantSeason) + "|"
                                   + std::to_string(year ? *year : 0);
        if (!out.empty()) {
            std::lock_guard<std::mutex> lk(tzCacheMu);
            tzCache[cacheKey] = { nowMs(), out };
            return reply(tzDown ? "partial" : "ok", out, 0);
        }
        if (tzDown) {
            std::lock_guard<std::mutex> lk(tzCacheMu);
            if (auto it = tzCache.find(cacheKey); it != tzCache.end())
                return reply("stale", it->second.second, nowMs() - it->second.first);
        }
        return reply(tzDown ? "indexer_down" : "empty", out, 0);
    };
    server.Get("/api/altsources", [&](const httplib::Request &req, httplib::Response &res) {
        // v=2 wraps the list in {status, ageMs, items}. The bare array stays the default for the APKs
        // that still ask without it (they parse an array or nothing).
        const bool v2 = req.has_param("v") && req.get_param_value("v") == "2";
        const std::string q = req.has_param("q") ? req.get_param_value("q") : std::string();
        if (q.empty() && torr->torznabEnabled()) { sendError(res, "missing query param: q", 400); return; }
        std::optional<int> year;
        if (req.has_param("year")) { try { int y = std::stoi(req.get_param_value("year")); if (y > 0) year = y; } catch (...) {} }
        int wantSeason = 0;
        if (req.has_param("s")) { try { wantSeason = std::stoi(req.get_param_value("s")); } catch (...) {} }
        const json r = findReleases(q, year, wantSeason);
        sendJson(res, v2 ? r : r["items"]);
    });

    // ---- «Желаемое»: titles no source carries, and the HDD downloader (server/Wanted.h) -----------
    // GET  /api/wanted                     the list, each with its download state/progress, + the HDD
    // POST /api/wanted {id, title, …}      add (catalog data wins over the client's); {id, remove:true}
    // GET  /api/wanted/releases?id=        the title's releases (Russian AND original title, merged)
    // POST /api/wanted/download {id, link, release}   fetch that release onto the HDD
    // POST /api/wanted/cancel {id}         stop it; partials go, finished episodes stay
    auto catalogTitle = [&](const std::string &id) -> json {
        const auto sp = getSnap();
        const json &cat = sp->parsed;
        if (!cat.is_object()) return nullptr;
        const auto ts = cat.find("titles");
        if (ts == cat.end() || !ts->is_object()) return nullptr;
        const auto t = ts->find(id);
        return (t != ts->end() && t->is_object()) ? *t : json(nullptr);
    };
    umpgw::WantedHooks wantedHooks;
    wantedHooks.addTorrent = [torr](const std::string &link, const std::string &title) -> std::optional<std::string> {
        auto r = torr->addByLink(link, title);
        if (!r) return std::nullopt;
        std::string h = *r;
        if (h.rfind("torr_", 0) == 0) h.erase(0, 5);
        return h;
    };
    wantedHooks.listFiles = [torr](const std::string &hash) -> std::optional<std::vector<umpgw::WantedSrcFile>> {
        auto r = torr->listFiles(hash);
        if (!r) return std::nullopt;
        std::vector<umpgw::WantedSrcFile> out;
        for (const auto &f : *r) out.push_back(umpgw::WantedSrcFile{ f.id, f.path, f.length });
        return out;
    };
    wantedHooks.streamUrl = [torr](const std::string &hash, int fileId, const std::string &path) {
        return torr->streamUrl(hash, fileId, path);
    };
    wantedHooks.dropTorrent = [torr](const std::string &hash) { torr->drop(hash); };
    std::mutex wantedMu;
    std::condition_variable wantedCv;
    bool wantedStop = false, wantedKick = false;   // guarded by wantedMu
    wantedHooks.libraryChanged = [&] {
        { std::lock_guard<std::mutex> lk(wantedMu); wantedKick = true; }
        wantedCv.notify_all();
    };
    wantedHooks.sourceOf = [&](const std::string &id) -> std::string {
        const json t = catalogTitle(id);
        if (!t.is_object()) return {};
        const auto av = t.find("available");
        if (av == t.end() || !av->is_boolean() || !av->get<bool>()) return {};
        const auto src = t.find("source");
        return (src != t.end() && src->is_string()) ? src->get<std::string>() : std::string("?");
    };
    auto wanted = umpgw::WantedStore::create((gwStateRoot() / "server_wanted.json").string(), localMediaDir,
                                             std::move(wantedHooks));
    if (wanted->hddConfigured()) std::cout << "HDD downloads: into " << localMediaDir << std::endl;
    // The supervisor: continues transfers that failed (a stalled swarm, a restart) every half minute, and
    // rebuilds the catalog once a download has finished so the title turns up as playable — through the
    // same guard as every other rebuild; a build already running means asking again shortly.
    std::thread wantedThread([&] {
        bool diskWasReady = false;
        unsigned appliedMetadata=0;
        // The HDD watch: the video files the HDD folder holds against the ones the PUBLISHED catalog was built
        // from (its projection's "localSig"). A difference — films put there, removed or swapped by hand or
        // while the gateway was off, a network share asleep during the build, a catalog cached by an older
        // gateway (the one whose scan missed every file on a UNC path, 2026-10-24) — rebuilds the catalog, so
        // the «На HDD» shelf follows the disk without anyone pressing anything. First look half a minute after
        // the start, then every ~10 minutes; not while a build runs — that build is reading the disk itself.
        int hddEveryS = 600;   // UMP_HDD_WATCH_S
        if (const char *w = std::getenv("UMP_HDD_WATCH_S")) { try { hddEveryS = std::max(1, std::stoi(w)); } catch (...) {} }
        auto nextHdd = std::chrono::steady_clock::now() + std::chrono::seconds(std::min(30, hddEveryS));
        for (;;) {
            const bool diskReady = mediaDirectory.status().value("state", std::string()) == "ready";
            const auto metadataNow=mediaSamples.generation();
            if (umediaCatalogMode && metadataNow!=appliedMetadata && !rebuilding.load() && reoverlaySnap()>=0)
                appliedMetadata=metadataNow;
            if (diskReady && !diskWasReady) nextHdd = std::chrono::steady_clock::now();
            diskWasReady = diskReady;
            if (diskReady && umediaCatalogMode && !rebuilding.load()
                && std::chrono::steady_clock::now() >= nextHdd) {
                nextHdd = std::chrono::steady_clock::now() + std::chrono::seconds(hddEveryS);
                const auto sp = getSnap();
                const json &pj = sp->projection;
                std::error_code ec;
                if (sp->parsed.is_object() && std::filesystem::is_directory(localMediaDir, ec)) {
                    mediaDirectory.scanProgress(0);
                    const auto inventory = umpgw::scanMediaFiles(localMediaDir,[&](size_t n){mediaDirectory.scanProgress(n);});
                    mediaDirectory.scanEnded(inventory.paths.size(),inventory.error);
                    if (inventory.error.empty()) for (const auto &[rel,rev]:inventory.revisions)
                        mediaSamples.add(std::filesystem::path(localMediaDir)/rel,rev);
                    if (inventory.error.empty() && (!pj.is_object() || localScanSig(inventory) != pj.value("localSig", std::string()))) {
                        const long long had = pj.is_object() ? pj.value("localFiles", -1LL) : -1LL;
                        std::cout << "HDD watch: " << inventory.paths.size() << " video file(s) on the HDD differ from the catalog's "
                                  << (had < 0 ? std::string("(no record)") : std::to_string(had)) << " - rebuilding the catalog" << std::endl;
                        std::lock_guard<std::mutex> lk(wantedMu);
                        wantedKick = true;
                    }
                }
            }
            bool kick = false;
            {
                std::unique_lock<std::mutex> lk(wantedMu);
                wantedCv.wait_for(lk, std::chrono::seconds(std::min(diskReady || localMediaDir.empty() ? 30 : 5, hddEveryS)), [&] { return wantedStop || wantedKick; });
                if (wantedStop) return;
                kick = wantedKick;
            }
            if (kick && umediaCatalogMode) {
                bool expected = false;
                if (rebuilding.compare_exchange_strong(expected, true)) {
                    { std::lock_guard<std::mutex> lk(wantedMu); wantedKick = false; }
                    if (manualRebuildThread.joinable()) manualRebuildThread.join();
                    setRebuild("running");
                    manualRebuildThread = std::thread([&] {
                        try {
                            auto fresh = buildSnap();
                            publishSnap(fresh);
                            writeSnapCache(fresh);
                            setRebuild("ok");
                            std::cout << "Catalog rebuilt for the HDD (a finished download / the folder changed)" << std::endl;
                        } catch (const std::exception &ex) {
                            setRebuild(std::string("failed: ") + ex.what());
                        } catch (...) {
                            setRebuild("failed: unknown");
                        }
                        rebuilding.store(false);
                    });
                } else {   // busy: give that build time to finish, then ask again
                    std::unique_lock<std::mutex> lk(wantedMu);
                    wantedCv.wait_for(lk, std::chrono::seconds(15), [&] { return wantedStop; });
                    if (wantedStop) return;
                    continue;
                }
            } else if (kick) {
                std::lock_guard<std::mutex> lk(wantedMu);
                wantedKick = false;
            }
            if (diskReady) wanted->tick();
        }
    });
    server.Get("/api/wanted", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string host = req.get_header_value("Host");
        sendJson(res, wanted->list(host.empty() ? std::string() : ("http://" + host),
                                   mediaDirectory.status(req.has_param("checkDisk"))));
    });
    householdPost("/api/wanted", [&](const httplib::Request &req, httplib::Response &res) {
        json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("id") || !b["id"].is_string()) { sendError(res, "body must contain id", 400); return; }
        const std::string id = b["id"].get<std::string>();
        if (b.contains("remove") && b["remove"].is_boolean() && b["remove"].get<bool>()) {
            wanted->remove(id);
            sendJson(res, json{{"ok", true}});
            return;
        }
        // What the catalog knows about the id wins: the client may hold a stale or session-only copy,
        // and the catalog's poster is the host-independent "__IMGHOST__" form.
        json in = json::object();
        for (const char *k : {"title", "origTitle", "poster", "imdbId", "type"})
            if (b.contains(k) && b[k].is_string()) in[k] = b[k];
        if (b.contains("year") && b["year"].is_number_integer()) in["year"] = b["year"];
        if (const json t = catalogTitle(id); t.is_object()) {
            for (const char *k : {"title", "origTitle", "poster", "imdbId", "type"})
                if (t.contains(k) && t[k].is_string() && !t[k].get<std::string>().empty()) in[k] = t[k];
            if (t.contains("year") && t["year"].is_number_integer() && t["year"].get<int>() > 0) in["year"] = t["year"];
        }
        in["id"] = id;
        std::string err;
        const json item = wanted->add(in, err);
        if (item.is_null()) { sendError(res, err, 400); return; }
        // Before anyone picks a release: is the film on umedia after all? The film matcher looks at once
        // and the card turns playable if it is (the list then says so — `source` in GET /api/wanted).
        const std::string tc = item.value("imdbId", std::string());
        if (filmMatchOn && item.value("type", std::string()) == "movie" && umpgw::wantedIsTconst(tc) && !movieMemo.hit(tc)) {
            { std::lock_guard<std::mutex> lk(filmMatchMu);
              filmMatchAsks.push_back(FilmAsk{ tc, item.value("title", std::string()), item.value("origTitle", std::string()), item.value("year", 0) }); }
            filmMatchCv.notify_all();
        }
        sendJson(res, json{{"ok", true}, {"item", item}});
    });
    server.Get("/api/wanted/releases", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string id = req.has_param("id") ? req.get_param_value("id") : std::string();
        const json it = wanted->item(id);
        if (!it.is_object()) { sendError(res, "этого тайтла нет в желаемом", 404); return; }
        const bool series = it.value("type", std::string()) == "series";
        const int y = it.value("year", 0);
        // A series is searched without its year: packs carry the year of their SEASON (2 hits vs 20).
        const std::optional<int> year = (!series && y > 0) ? std::optional<int>(y) : std::nullopt;
        std::vector<std::string> queries;
        for (const char *k : {"title", "origTitle"}) {
            const std::string q = it.value(k, std::string());
            if (!q.empty() && std::find(queries.begin(), queries.end(), q) == queries.end()) queries.push_back(q);
        }
        if (queries.empty()) { sendError(res, "у тайтла нет названия для поиска", 400); return; }
        // Both names at once: Jackett takes 10-30 s per sweep, so the two run against it in parallel.
        std::vector<std::future<json>> runs;
        for (const auto &q : queries)
            runs.push_back(std::async(std::launch::async, [&findReleases, q, year] { return findReleases(q, year, 0); }));
        json items = json::array();
        std::set<std::string> seen;
        std::vector<std::string> statuses;
        long long ageMs = 0;
        for (auto &f : runs) {
            const json r = f.get();
            statuses.push_back(r.value("status", std::string()));
            ageMs = std::max(ageMs, r.value("ageMs", 0LL));
            for (const auto &x : r.value("items", json::array()))
                if (seen.insert(x.value("link", std::string())).second && items.size() < 30) items.push_back(x);
        }
        auto any = [&](const char *s) { return std::find(statuses.begin(), statuses.end(), s) != statuses.end(); };
        const std::string status = !items.empty()
            ? (any("stale") ? "stale" : (any("partial") || any("indexer_down")) ? "partial" : "ok")
            : any("not_configured") ? "not_configured" : any("indexer_down") ? "indexer_down" : "empty";
        sendJson(res, json{{"status", status}, {"ageMs", ageMs}, {"items", items}, {"queries", queries}});
    });
    householdPost("/api/wanted/download", [&](const httplib::Request &req, httplib::Response &res) {
        json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("id") || !b["id"].is_string() || !b.contains("link") || !b["link"].is_string()) {
            sendError(res, "body must contain id and link", 400); return;
        }
        const std::string release = b.contains("release") && b["release"].is_string() ? b["release"].get<std::string>() : std::string();
        std::string err;
        if (!wanted->startDownload(b["id"].get<std::string>(), b["link"].get<std::string>(), release, err, b.value("preview",false))) {
            sendError(res, err, 409); return;
        }
        sendJson(res, json{{"ok", true}});
    });
    for (const std::string action : {"pause","resume","confirm"}) {
        householdPost(("/api/wanted/"+action).c_str(),[&,action](const httplib::Request &req,httplib::Response &res) {
            const auto b=json::parse(req.body,nullptr,false);
            if (!b.is_object() || !b.contains("id") || !b["id"].is_string()) { sendError(res,"id required",400); return; }
            std::string err;
            const auto id=b["id"].get<std::string>();
            const auto expected=b.value("jobId",std::string());
            const bool ok=action=="pause" ? wanted->pause(id,err,expected) : wanted->activate(id,err,expected);
            if (!ok) { sendError(res,err,409); return; }
            sendJson(res,json{{"ok",true}});
        });
    }
    householdPost("/api/wanted/cancel", [&](const httplib::Request &req, httplib::Response &res) {
        json b = json::parse(req.body, nullptr, false);
        if (!b.is_object() || !b.contains("id") || !b["id"].is_string()) { sendError(res, "body must contain id", 400); return; }
        sendJson(res, json{{"ok", true}, {"cancelled", wanted->cancel(b["id"].get<std::string>())}});
    });

    // GET /api/title/resolve?id=imdb_tt…[&title=&orig=&year=] — "is this film playable after all?", asked by
    // the title page of a card the catalog calls «нет источника». A catalog card that plays → its source; a
    // film → the umedia film matcher's memo, else ONE live umedia search right now (Russian title, then the
    // original; title/orig/year from the catalog card, or from the query for a film outside the catalog).
    // A hit is spliced into the catalog within a second or two and /api/streams plays it at once.
    // {available, source?, poster?}; 503 + retryable when umedia's search did not answer.
    server.Get("/api/title/resolve", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string id = req.has_param("id") ? req.get_param_value("id") : std::string();
        if (id.empty()) { sendError(res, "missing query param: id", 400); return; }
        // Kids mode: a title off the kids list has no source as far as a child is concerned (and must not
        // set off a provider search on the child's behalf).
        if (const auto kc = kidsCapFor(req); kc && !kidsAllowsId(*kc, id)) { sendJson(res, json{{"available", false}}); return; }
        const std::string host = req.get_header_value("Host");
        const std::string imghost = host.empty() ? std::string() : ("http://" + host);
        auto withHost = [&](std::string u) {
            if (const size_t p = u.find("__IMGHOST__"); p != std::string::npos) u.replace(p, 11, imghost);
            return u;
        };
        const json t = catalogTitle(id);
        if (t.is_object()) {
            const auto av = t.find("available");
            if (av != t.end() && av->is_boolean() && av->get<bool>()) {
                sendJson(res, json{{"available", true}, {"source", t.value("source", std::string())}});
                return;
            }
        }
        const std::string type = t.is_object() ? t.value("type", std::string()) : (req.has_param("type") ? req.get_param_value("type") : std::string("movie"));
        std::string tc = t.is_object() ? t.value("imdbId", std::string()) : std::string();
        if (tc.empty() && id.rfind("imdb_", 0) == 0) tc = id.substr(5);
        if (type != "movie" || !umpgw::wantedIsTconst(tc)) { sendJson(res, json{{"available", false}}); return; }
        auto answer = [&](const umpgw::UmediaMovieMemo::Hit &h) {
            { std::lock_guard<std::mutex> lk(filmMatchMu); filmMatchAsks.push_back(FilmAsk{ tc, {}, {}, 0 }); }   // into the catalog too
            filmMatchCv.notify_all();
            json out{{"available", true}, {"source", "umedia"}};
            if (!h.poster.empty()) out["poster"] = withHost(proxiedPoster(h.poster));
            sendJson(res, out);
        };
        if (const auto h = movieMemo.hit(tc)) { answer(*h); return; }
        // A miss looked at within the hour is the answer as it stands; an older one is asked again — the
        // viewer is on that very page, which is worth one request.
        if (!filmMatchOn || movieMemo.recentMiss(tc, 3600LL * 1000)) { sendJson(res, json{{"available", false}}); return; }
        FilmAsk a{ tc, t.is_object() ? t.value("title", std::string()) : (req.has_param("title") ? req.get_param_value("title") : std::string()),
                   t.is_object() ? t.value("origTitle", std::string()) : (req.has_param("orig") ? req.get_param_value("orig") : std::string()),
                   t.is_object() ? t.value("year", 0) : 0 };
        if (!t.is_object() && req.has_param("year")) { try { a.year = std::stoi(req.get_param_value("year")); } catch (...) {} }
        if (a.title.empty() && a.orig.empty()) { sendJson(res, json{{"available", false}}); return; }
        const auto [look, hit] = lookUpFilm(a);
        if (look == FilmLook::Hit && hit) { answer(*hit); return; }
        if (look == FilmLook::Failed) { sendJson(res, json{{"error", "umedia search did not answer"}, {"retryable", true}}, 503); return; }
        sendJson(res, json{{"available", false}});
    });

    // ---- progress -----------------------------------------------------------
    server.Get("/api/progress", [&](const httplib::Request &req, httplib::Response &res) {
        const std::string profile = req.has_param("profile") ? req.get_param_value("profile") : std::string();
        // `limit` (default 12, back-compat with clients that don't ask): 12 is the size of the
        // «Продолжить» row, which is the right answer for RENDERING but the wrong one for SYNCING —
        // the client seeds its whole local store from this reply, so a hard 12 silently truncated the
        // device's history on every launch. A syncing client asks for a large limit; the row still
        // gets 12 because it slices its own result.
        int limit = 12;
        if (req.has_param("limit")) { try { limit = std::stoi(req.get_param_value("limit")); } catch (...) {} }
        if (limit <= 0 || limit > 5000) limit = 12;
        // Most recently WATCHED first, each dated row carrying its `updatedMs` — what the client's
        // newest-wins merge compares (server/ProgressSync.h has the protocol).
        const std::vector<ump::ProgressEntry> rows = recentProgress(limit, profile);
        json arr = toJsonArray(rows);
        const httplib::Request noReq;   // the episode's canonical identity, whatever source a client picked
        for (size_t i = 0; i < rows.size() && i < arr.size(); ++i) {
            const ump::ProgressEntry &r = rows[i];
            if (r.preferences) {
                arr[i]["prefsVersion"] = 1;
                arr[i]["subId"] = r.preferences->subtitle;
                arr[i]["contentDelayMs"] = r.preferences->contentDelayMs;
            }
            if (const long long st = r.updatedMs > 0 ? r.updatedMs : progressStamps.get(umpgw::progressKey(r.id, r.s, r.e, r.dub, r.profile)); st > 0)
                arr[i]["updatedMs"] = st;
            // Watched to the end at some point, whatever the position says now (a rewatch from the start).
            if (const long long fin = progressFinished.get(r.profile, r.id, r.s, r.e); fin > 0)
                arr[i]["finishedMs"] = fin;
            // Where the credits of THIS row's file begin, on the row's own timeline (Credits.h creditsAt:
            // the measured start for the same file, the distance from the end for another release) — so
            // the client's "effectively watched" rule (past the credits = watched) holds for a continue
            // card of an episode stopped during the credits, not only inside the player. Analysed episodes
            // only: an estimate is good enough for a card, not for declaring an episode seen.
            if (r.s > 0 && r.e > 0 && r.durationMs > 0)
                if (const long long at = credits.creditsAtFor(prepKey(r.id, r.s, r.e, noReq), r.durationMs); at > 0)
                    arr[i]["creditsMs"] = at;
            arr[i]["watched"] = arr[i].value("finishedMs", 0LL) > 0 ||
                ump::watchedAt(r.positionMs, r.durationMs, arr[i].value("creditsMs", -1LL));
        }
        // Enrich raw-umedia-ref entries (a series opened from SEARCH is keyed by its playlist_url, not
        // a catalog id) with title/poster from the crawl index, so the client's continue row can render
        // them — without this such an entry had no display data anywhere and silently vanished from
        // «Продолжить просмотр». Poster placeholder __IMGHOST__ → the host the client reached us on,
        // exactly like /api/umedia/lookup.
        //
        // Then per-EPISODE metadata (RU name + still frame) from the episode store, so the card shows
        // the episode's own frame instead of a cropped show poster, and the row's "imdbId" — the
        // client keeps losing it for these titles, and every later /api/umedia/series ask is better
        // with it. The tconst: straight from an imdb_ id; for a raw umedia ref, the resolver on its
        // crawl record (RU title, each '/' half, original title, year ±1 — the old title-only match
        // missed «Бункер / Укрытие», «Похищенная», «Анатомия страсти / Анатомия Грей»); for a catalog
        // id, the catalog title's own. A row the store cannot answer yet queues a fetch and is served
        // as-is — this is the client's sync call and must never wait on the network.
        {
            const std::string host = req.get_header_value("Host");
            const auto sp = getSnap();
            const json *titles = (sp->parsed.is_object() && sp->parsed.contains("titles") && sp->parsed["titles"].is_object())
                                     ? &sp->parsed["titles"] : nullptr;
            auto pointHere = [&](std::string ps) {
                if (!host.empty())
                    if (auto at = ps.find("__IMGHOST__"); at != std::string::npos) ps.replace(at, 11, "http://" + host);
                return ps;
            };
            for (auto &o : arr) {
                if (!o.is_object() || !o.contains("id")) continue;
                const std::string id = o.value("id", std::string());
                std::string tconst;
                bool guessed = false;                                // the resolver's answer, not a carried id
                umpgw::CrawlSeriesKey rec;
                if (id.find("cat_id=") != std::string::npos && tconstResolver.crawlRecord(id, rec)) {
                    // By cat_id, not the exact URL: the site renamed its endpoint between crawls
                    // (serials.php -> search.php) and exact matching silently dropped every card.
                    o["title"] = rec.title;
                    if (!rec.poster.empty()) o["poster"] = pointHere(rec.poster);
                    if (rec.year) o["year"] = rec.year;
                    o["type"] = "series";                            // the crawl index is series-only
                    tconst = tconstResolver.forTitle(rec.title, rec.orig, rec.year, rec.country);
                    guessed = !tconst.empty();
                } else if (id.rfind("imdb_", 0) == 0) {
                    tconst = id.substr(5);
                } else if (titles) {
                    if (auto it = titles->find(id); it != titles->end() && it->value("type", std::string()) == "series")
                        tconst = tconstForCatalogTitle(tconstResolver, id, *it, sp->idToRef, &guessed);
                }
                // What a client told us on POST (it had the tconst from a title page) when the resolver has
                // nothing — the resolver wins otherwise: it is the same answer for every device.
                if (!umpgw::isTconst(tconst)) { tconst = progressImdb.get(id); guessed = false; }
                if (!umpgw::isTconst(tconst)) continue;
                o["imdbId"] = tconst;
                // Marked like /api/umedia/series does: a guess is for display, not for a client to store
                // and POST back (progressImdb would then serve it after a resolver fix refuses it).
                if (guessed) o["imdbIdSource"] = "resolver";
                const int s = o.value("s", 0), e = o.value("e", 0);
                if (s <= 0 || e <= 0 || sp->usesSourceEpisodes(id)) continue;
                std::string name, still;
                if (epMeta.episode(tconst, s, e, name, still)) {
                    if (!name.empty()) o["ep"] = name;
                    if (!still.empty()) o["still"] = pointHere(proxiedPoster(still));
                }
                if (epMeta.needs(tconst, s, e)) epMeta.ensureAsync(tconst, s, e);   // the NEXT sync has it
            }
        }
        res.set_header("X-UMP-Clock-Ms", std::to_string(nowMs()));
        sendJson(res, arr);
    });

    // Every finish the gateway knows (ProgressFinished), `profile` optional: [{profile, id, s, e, finishedMs}].
    // For «what have I never seen / seen to the end» over the whole history (tools/troy_mcp).
    householdPost("/api/progress/sessions", [&](const httplib::Request &req, httplib::Response &res) {
        const auto rows = json::parse(req.body,nullptr,false);
        const auto profile = umpgw::kidsPercentDecode(req.get_header_value("X-UMP-Profile"));
        if (!rows.is_array() || rows.size() > 64) { sendError(res,"Неверный список сеансов",400); return; }
        auto current = json::array();
        auto tvStarts = json::array();
        int status = 400;
        try {
            std::lock_guard lock(profilesMutex);
            for (const auto &row : rows) {
                const auto owner = row.value("profile",std::string());
                if (!profile.empty() && owner != profile) { sendError(res,"profile mismatch",400); return; }
                if (!viewerProfiles.retiredLocked(owner,row.value("startMs",0LL))) current.push_back(row);
            }
            status = watchSessions.record(current, profile, &tvStarts, nowMs());
        } catch (const json::exception &) {}
        for (const auto &play : tvStarts) {
            httplib::Request policy;
            policy.params.emplace("profile",play.at("profile").get<std::string>());
            policy.params.emplace("src","umedia");
            const auto id = play.at("id").get<std::string>();
            if (parentalMaxAge >= 0 || kidsCapFor(policy) || blockedFor(policy,id)) continue;
            auto listing = tvSeriesListing(id);
            const auto series = play.at("series").get<std::string>();
            if (umediaCatKey(listing) != series) {
                if (!id.starts_with("userial_")) continue;
                // A crawl index can move while the TV is playing. Use the original show's stable catalogue ID.
                const auto index = seriesIdxNow();
                const auto hit = std::find_if(index->v.begin(),index->v.end(),[&](const auto &entry) {
                    return umediaCatKey(entry.ref) == series;
                });
                if (hit == index->v.end()) continue;
                listing = ump::umedia::seriesListingRef(hit->ref);
            }
            if (!listing.empty()) {
                const int sn = play.at("s").get<int>(), en = play.at("e").get<int>();
                std::cout << "cache: device playback s" << sn << "e" << en << ", PC look-ahead" << std::endl;
                prepareNext(listing, sn, en, policy, umpgw::parsePlayerEngine(play.at("engine").get<std::string>()));
            }
        }
        if (status != 200) { sendError(res,"Не удалось принять сеансы просмотра",status); return; }
        if (!kidsCapFor(req)) {
            for (const auto &row : current) if (!ytHistory.recordSession(row)) {
                sendError(res,"Не удалось сохранить позицию YouTube",503); return;
            }
        }
        sendJson(res, {{"ok",true}});
    });
    server.Get("/api/progress/sessions", [&](const httplib::Request &req, httplib::Response &res) {
        long long from = 0, to = std::numeric_limits<long long>::max();
        try {
            if (req.has_param("fromMs")) from=std::stoll(req.get_param_value("fromMs"));
            if (req.has_param("toMs")) to=std::stoll(req.get_param_value("toMs"));
        } catch (...) { sendError(res,"invalid time range",400); return; }
        const auto profile = kidsCapFor(req) ? umpgw::kidsPercentDecode(req.get_header_value("X-UMP-Profile"))
                                              : req.get_param_value("profile");
        if (kidsCapFor(req) && profile.empty()) { sendError(res,"missing viewer",400); return; }
        sendJson(res, watchSessions.list(from,to,profile));
    });
    server.Get("/api/progress/finished", [&](const httplib::Request &req, httplib::Response &res) {
        sendJson(res, progressFinished.list(req.has_param("profile") ? req.get_param_value("profile") : std::string()));
    });

    // One lock around compare+save+stamp for POST /api/progress and its rename below, so two devices posting
    // the same episode cannot interleave into "older saved last", nor a save into a rename.
    householdPost("/api/progress", [&](const httplib::Request &req, httplib::Response &res) {
        json body;
        try {
            body = json::parse(req.body);
        } catch (const std::exception &) {
            sendError(res, "invalid JSON body", 400);
            return;
        }
        if (!body.is_object() ||
            !body.contains("id") || !body.contains("s") || !body.contains("e") ||
            !body.contains("positionMs") || !body.contains("durationMs")) {
            sendError(res, "body must contain id, s, e, positionMs, durationMs", 400);
            return;
        }
        std::string id, dub, profile;
        int s = 0, e = 0;
        int64_t positionMs = 0, durationMs = 0;
        try {
            id = body.at("id").get<std::string>();
            s = body.at("s").get<int>();
            e = body.at("e").get<int>();
            positionMs = body.at("positionMs").get<int64_t>();
            durationMs = body.at("durationMs").get<int64_t>();
            dub = body.value("dub", std::string());
            profile = body.value("profile", std::string());
        } catch (const std::exception &) {
            sendError(res, "invalid field types in body", 400);
            return;
        }
        // Optional "imdbId" (clients since 2026-09-23 carry the title's tconst with every save): a fact about
        // the TITLE, not this version of the position, so it is noted whether or not the position below
        // wins — and never fails the request (absent, null, not a tconst: ignored).
        if (auto it = body.find("imdbId"); it != body.end() && it->is_string())
            if (const std::string t = it->get<std::string>(); umpgw::isTconst(t)) progressImdb.note(id, t);
        const auto incoming = umpgw::effectiveStamp(umpgw::claimedStamp(body), nowMs());
        umpgw::ViewerHistory::Save save{id,dub,profile,s,e,positionMs,durationMs,incoming};
        if (body.value("prefsVersion", 0) == 1) {
            if ((body.contains("subId") && !body["subId"].is_string()) ||
                (body.contains("contentDelayMs") && !body["contentDelayMs"].is_number_integer())) {
                sendError(res, "invalid playback preferences", 400); return;
            }
            save.preferences = ump::PlaybackPreferences{body.value("subId", std::string()).substr(0,512),
                                                       std::clamp(body.value("contentDelayMs",0),-10000,10000)};
        }
        if (s > 0 && e > 0) {
            const httplib::Request noReq;
            save.credits = credits.creditsAtFor(prepKey(id,s,e,noReq),durationMs);
        }
        std::lock_guard lock(profilesMutex);
        if (viewerProfiles.retiredLocked(profile,incoming)) {
            sendJson(res,{{"ok",true},{"applied",false},{"reason","profile removed"}}); return;
        }
        auto [status,result] = viewingHistory.record(save);
        sendJson(res,result,status);
    });
    // A viewer renamed: every history row of `from` becomes `to`'s. Where both have the same episode the newer
    // copy stays — by stamp, then by the store's seq, the order GET /api/progress uses. Made for 01.11.2026:
    // the TV never had a name of its own, so the app's placeholder «Гость» carried the owner's whole history
    // (the owner is Зритель; the client moves it once, ProgressStore::renameDefaultProfile). A kids profile's
    // history never moves, either way; a TV in kids mode does not get here at all (not a kids route).
    householdPost("/api/progress/rename", [&](const httplib::Request &req, httplib::Response &res) {
        const json b = json::parse(req.body, nullptr, false);
        const std::string from = b.is_object() ? b.value("from", std::string()) : std::string();
        const std::string to = b.is_object() ? b.value("to", std::string()) : std::string();
        if (from.empty() || to.empty() || from == to || from.size() > 64 || to.size() > 64) {
            sendError(res, "body must name two different profiles: {from, to}", 400);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(profilesMutex);
            for (const auto &p : profiles) {
                if (!p.is_object() || !p.value("isKids", false)) continue;
                const std::string pid = p.value("id", std::string()), name = p.value("name", std::string());
                if (from == pid || from == name || to == pid || to == name) {
                    sendError(res, "a kids profile's history does not move", 403);
                    return;
                }
            }
        }
        std::lock_guard<std::mutex> lk(progressMergeMu);
        std::set<std::string> keepTarget;
        for (const auto &r : progress.recent(-1, from)) {
            const auto have = progress.get(r.id, r.s, r.e, r.dub, to);
            if (!have) continue;
            const std::string tk = umpgw::progressKey(r.id, r.s, r.e, r.dub, to);
            const long long sf = progressStamps.get(umpgw::progressKey(r.id, r.s, r.e, r.dub, from));
            const long long st = progressStamps.get(tk);
            if (sf != st ? st > sf : have->seq > r.seq) keepTarget.insert(tk);
        }
        const int moved = progress.renameProfile(from, to, keepTarget);
        progressStamps.renameProfile(from, to, keepTarget);
        progressFinished.renameProfile(from, to);
        std::cout << "progress: profile \"" << from << "\" renamed to \"" << to << "\" - " << moved << " rows moved, "
                  << keepTarget.size() << " kept the newer copy " << to << " had" << std::endl;
        sendJson(res, json{{"ok", true}, {"moved", moved}, {"keptTarget", static_cast<int>(keepTarget.size())}});
    });

    int port = 8770;   // UMP_PORT overrides (integration tests use an isolated port to avoid collisions)
    if (const char *pe = std::getenv("UMP_PORT")) { try { int p = std::stoi(pe); if (p > 0 && p < 65536) port = p; } catch (...) {} }
    std::cout << "UmediaPlus gateway on http://localhost:" << port << std::endl;
    // UMP_BIND overrides the listen address (default all interfaces); set 127.0.0.1 to keep the gateway
    // off the LAN entirely (e.g. when only this PC's client uses it).
    std::string bind = "0.0.0.0";
    if (const char *be = std::getenv("UMP_BIND"); be && *be) bind = be;
    memMark("before listen");
    g_server = &server;                  // SIGINT/SIGTERM → onSignal → server.stop() → listen() returns (#42)
    g_wakeLongPolls = [&] { std::lock_guard<std::mutex> lk(remoteMutex); remoteCv.notify_all(); };
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    if (hddKeepWarm.on()) {
        hddKeepWarm.start();
        std::cout << "HDD keep-warm: 16 KB from " << localMediaDir << " when it was not read for "
                  << hddWarmOpt.intervalMs / 1000 << " s and a TV is active (UMP_HDD_KEEPWARM_S=0 turns it off)" << std::endl;
    }
    server.listen(bind, port);

    // Server stopped: let the background rebuild finish so its captured locals outlive it.
    // The prewarm is pure cache-filling with nothing to finish — tell it to quit and wake it out of
    // its inter-pass wait, so shutdown doesn't block for the remainder of that sleep.
    g_shuttingDown.store(true);   // also set on the non-signal path (normal listen() return)
    // The «Желаемое» supervisor first: it may be about to start a catalog rebuild, and that thread is
    // joined below — it must not be reassigned once that join has begun.
    { std::lock_guard<std::mutex> lk(wantedMu); wantedStop = true; }
    wantedCv.notify_all();
    if (wantedThread.joinable()) wantedThread.join();
    wanted->shutdown();
    { std::lock_guard<std::mutex> lk(filmMatchMu); filmMatchStop = true; }   // a search in flight ends within its timeout
    filmMatchCv.notify_all();
    if (filmMatchThread.joinable()) filmMatchThread.join();
    { std::lock_guard<std::mutex> lk(prewarmMu); prewarmStop.store(true); }
    prewarmCv.notify_all();
    { std::lock_guard<std::mutex> lk(resumePrepMu); resumePrepStop.store(true); }
    resumePrepCv.notify_all();
    { std::lock_guard<std::mutex> lk(epFillMu); epFillStop = true; }
    epFillCv.notify_all();
    { std::lock_guard<std::mutex> lk(ytmRefreshMu); ytmRefreshStop = true; }
    ytmRefreshCv.notify_all();
    if (resumePrepThread.joinable()) resumePrepThread.join();
    if (prewarmThread.joinable()) prewarmThread.join();
    if (rebuildThread.joinable()) rebuildThread.join();
    if (manualRebuildThread.joinable()) manualRebuildThread.join();
    if (seriesIdxThread.joinable()) seriesIdxThread.join();
    if (epFillThread.joinable()) epFillThread.join();
    if (ytmRefreshThread.joinable()) ytmRefreshThread.join();   // a fetch in flight ends within one InnerTube call
    epMeta.stop();   // joins the fetch workers (a fetch in flight ends within the relay client's timeout) + writes the cache
    ageRatings.stop();   // before the snapshot its source reads goes away; writes age_ratings.json
    recMeta.stop();      // before the snapshot its source reads goes away; writes rec_meta.json
    return 0;
}
