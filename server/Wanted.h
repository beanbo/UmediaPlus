#pragma once
#include "DiskSpace.h"
// «Желаемое» (the wanted list) and the HDD downloader. Server-only (Downloads.h pulls in httplib).
//
// WHY. Until 2026-10-23 a title no source carried could still be "available" through Torznab →
// TorrServer: pressing play searched the owner's indexers, added the most-seeded release and streamed
// it. On the television that was 11-15 s of spinner and then a 404 more often than not — that evening
// «Игра в имитацию» failed three times in a row — and the owner's verdict was that torrents work
// terribly as a source. Sources are umedia and the HDD now. A title neither carries gets «В желаемое»
// on its page instead, and on the PC the owner picks which release of a wished title to fetch onto the
// HDD: the same torznab candidate list the player's «Источник» menu used to offer, except that the
// release is downloaded WHOLE before anyone sits down to watch it. A slow or briefly dead swarm costs
// time in the background, never an evening.
//
// HOW. The release goes into TorrServer (the torrent client this PC already runs) and every video file
// of it is read through TorrServer's HTTP stream by a DownloadManager of its own (resume, retries,
// progress) into <HDD>/.incoming. A finished file is moved into the library, in the folders the owner
// keeps on the network HDD (Z:\Media → \\fileserver\…\Media) —
//   <HDD>/Фильмы/<Название> (<год>) [<tconst>]/<Название> (<год>).<ext>                 a film
//   <HDD>/Сериалы/<Название> (<год>) [<tconst>]/Сезон N/<Название> SxxEyy.<ext>         a series episode
// — and once the whole release is in, movie.nfo / tvshow.nfo (Russian title, original title, year, the
// IMDb id, the poster) goes next to it. The local scan reads the .nfo, merges the files into the very
// imdb_<tconst> card that was wished for, and the catalog build kicked by libraryChanged shows that
// card as playable from the HDD.
//
// NAMES. MinGW's std::filesystem takes and gives narrow strings as UTF-8 (measured 2026-10-24: a Cyrillic
// name comes back from iteration as UTF-8, a UTF-8 string opens it, and a cp1251 one THROWS), httplib
// serves /local through UTF-8 → wide too, so Russian names are fine end to end. What must stay ASCII is
// any path that reaches a narrow-string std::ofstream — that is fopen in the ANSI code page: the HDD root
// and the DownloadManager's .incoming (hex names). Hence an ASCII root (the UNC path, not «Z:\Media»), and
// the Cyrillic only below it. The library scan skips dot-folders, so the partials are never films.
#include <nlohmann/json.hpp>

#include "AtomicFile.h"
#include "Downloads.h"
#include "LocalMedia.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace umpgw {

// ---- names (pure, unit-tested) -----------------------------------------------------------------

// A title as a Windows file/folder name, letters of any script kept: the characters Windows refuses in a
// name (< > : " / \ | ? * and control characters) become spaces, spaces collapse, no leading/trailing
// space or dot (Windows strips those and the path stops matching), at most 60 characters — cut at a word
// when there is one (the UNC root, two folders and the file must stay under MAX_PATH). Malformed UTF-8 is
// dropped. "" when nothing usable is left.
inline std::string wantedSafeName(const std::string &utf8) {
    std::vector<std::string> cps;   // one code point per entry, as UTF-8
    for (size_t i = 0; i < utf8.size();) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (len == 0 || i + len > utf8.size()) { ++i; continue; }
        bool ok = true;
        for (size_t k = 1; k < len; ++k)
            if ((static_cast<unsigned char>(utf8[i + k]) & 0xC0) != 0x80) { ok = false; break; }
        if (!ok) { ++i; continue; }
        std::string cp = utf8.substr(i, len);
        i += len;
        if (len == 1) {
            const char ch = cp[0];
            if (static_cast<unsigned char>(ch) < 0x20 || std::string("<>:\"/\\|?*").find(ch) != std::string::npos) cp = " ";
        } else if (cp == "\xC2\xA0") {
            cp = " ";   // no-break space
        }
        if (cp == " " && (cps.empty() || cps.back() == " ")) continue;
        cps.push_back(cp);
    }
    auto trim = [](std::vector<std::string> &v) {
        while (!v.empty() && (v.back() == " " || v.back() == ".")) v.pop_back();
        size_t b = 0;
        while (b < v.size() && (v[b] == " " || v[b] == ".")) ++b;
        v.erase(v.begin(), v.begin() + static_cast<long>(b));
    };
    trim(cps);
    constexpr size_t kMax = 60;
    if (cps.size() > kMax) {
        size_t cut = kMax;
        for (size_t k = kMax; k > kMax / 2; --k)
            if (cps[k] == " ") { cut = k; break; }
        cps.resize(cut);
        trim(cps);
    }
    std::string out;
    for (const auto &cp : cps) out += cp;
    return out;
}

// "tt" + digits — the only shape of an IMDb id that may end up in a path.
inline bool wantedIsTconst(const std::string &s) {
    if (s.size() < 4 || s.size() > 14 || s.compare(0, 2, "tt") != 0) return false;
    return std::all_of(s.begin() + 2, s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// The name of a wished title on the HDD: its Russian title (the card's, the one the folders around it
// are named in), else the original one, else the tconst.
inline std::string wantedBaseName(const std::string &title, const std::string &origTitle, const std::string &tconst) {
    std::string n = wantedSafeName(title);
    if (n.empty()) n = wantedSafeName(origTitle);
    if (n.empty()) n = wantedIsTconst(tconst) ? tconst : std::string("Title");
    return n;
}

// "<Name> (<year>) [<tconst>]" — the library folder of a wished title.
inline std::string wantedFolder(const std::string &name, int year, const std::string &tconst) {
    std::string f = name;
    if (year > 1800 && year < 2200) f += " (" + std::to_string(year) + ")";
    if (wantedIsTconst(tconst)) f += " [" + tconst + "]";
    return f;
}

// The top-level folders of the owner's media disk the downloads go into («Фильмы», «Сериалы»).
inline std::string wantedKindFolder(bool series) {
    return series ? "\xD0\xA1\xD0\xB5\xD1\x80\xD0\xB8\xD0\xB0\xD0\xBB\xD1\x8B"     // Сериалы
                  : "\xD0\xA4\xD0\xB8\xD0\xBB\xD1\x8C\xD0\xBC\xD1\x8B";             // Фильмы
}

inline std::string wantedLower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// ".mkv" (lowercased, with the dot) of a path, "" when it has none.
inline std::string wantedExt(const std::string &path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash) || path.size() - dot > 6) return {};
    return wantedLower(path.substr(dot));
}

// The season a release folder stands for: what the library scan understands ("Season 2", "Сезон 2"),
// plus the spellings release packs use besides ("2 сезон", "2 Season", "S02"). -1 = not a season folder.
inline int wantedSeasonOfDir(const std::string &seg) {
    if (const int s = ump::seasonFromFolder(seg); s >= 0) return s;
    const std::string low = wantedLower(seg);
    if (low.size() >= 2 && low.size() <= 3 && low[0] == 's'
        && std::all_of(low.begin() + 1, low.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        return std::stoi(low.substr(1));
    size_t i = 0;
    std::string num;
    while (i < low.size() && std::isdigit(static_cast<unsigned char>(low[i])) && num.size() < 2) num += low[i++];
    if (num.empty() || (i < low.size() && std::isdigit(static_cast<unsigned char>(low[i])))) return -1;
    while (i < low.size() && (low[i] == ' ' || low[i] == '_' || low[i] == '.' || low[i] == '-')) ++i;
    const std::string rest = low.substr(i);
    // "сезон" in UTF-8, either case of its first letter (std::tolower leaves Cyrillic bytes alone).
    if (rest.rfind("season", 0) == 0 || rest.rfind("\xD1\x81\xD0\xB5\xD0\xB7\xD0\xBE\xD0\xBD", 0) == 0
        || rest.rfind("\xD0\xA1\xD0\xB5\xD0\xB7\xD0\xBE\xD0\xBD", 0) == 0)
        return std::stoi(num);
    return -1;
}

struct WantedSrcFile { int id = 0; std::string path; long long length = 0; };
struct WantedPlannedFile {
    int id = 0;
    std::string path;        // inside the torrent
    long long length = 0;
    std::string dest;        // relative to the HDD root, '/'-separated
    int season = 0, episode = 0;
};

// Which files of a release to fetch and where each one goes.
//   film:   the largest video file (samples and trailers ride along in many releases) →
//           "<folder>/<name> (<year>).<ext>";
//   series: every video file but samples/trailers, numbered by the tag in its name (S01E02, 1x02),
//           else by its season folder and its place in name order → "<folder>/Сезон N/<name> SxxEyy.<ext>".
// Specials (season 0) are left out — the library scan renumbers seasons to 1..N, and a «Сезон 0» would
// push the real first season onto the second tab. Two files claiming one episode: the larger one stays.
inline std::vector<WantedPlannedFile> planWantedFiles(const std::vector<WantedSrcFile> &files, bool series,
                                                      const std::string &folder, const std::string &name, int year) {
    std::vector<WantedSrcFile> vids;
    for (const auto &f : files)
        if (f.length > 0 && ump::isVideoExt(wantedExt(f.path))) vids.push_back(f);
    if (vids.empty()) return {};
    auto isExtra = [](const WantedSrcFile &f) {
        const std::string low = wantedLower(f.path);
        return low.find("sample") != std::string::npos || low.find("trailer") != std::string::npos;
    };
    std::vector<WantedSrcFile> main;
    for (const auto &f : vids) if (!isExtra(f)) main.push_back(f);
    if (main.empty()) main = vids;

    std::vector<WantedPlannedFile> out;
    if (!series) {
        const auto big = std::max_element(main.begin(), main.end(),
                                          [](const WantedSrcFile &a, const WantedSrcFile &b) { return a.length < b.length; });
        WantedPlannedFile p;
        p.id = big->id; p.path = big->path; p.length = big->length;
        p.dest = folder + "/" + name + (year > 1800 && year < 2200 ? " (" + std::to_string(year) + ")" : std::string())
               + wantedExt(big->path);
        out.push_back(std::move(p));
        return out;
    }

    std::sort(main.begin(), main.end(), [](const WantedSrcFile &a, const WantedSrcFile &b) { return a.path < b.path; });
    struct Pick { WantedSrcFile f; int s = 1; int e = 0; };
    std::vector<Pick> tagged, untagged;
    for (const auto &f : main) {
        std::vector<std::string> seg;
        std::string cur;
        for (char ch : f.path) {
            if (ch == '/' || ch == '\\') { seg.push_back(cur); cur.clear(); }
            else cur += ch;
        }
        seg.push_back(cur);
        std::string base = seg.back();
        if (const size_t dot = base.find_last_of('.'); dot != std::string::npos) base.resize(dot);
        int folderSeason = -1;
        for (size_t d = 0; d + 1 < seg.size(); ++d)
            if (const int s = wantedSeasonOfDir(seg[d]); s >= 0) folderSeason = s;
        const ump::EpisodeTag tag = ump::parseEpisodeTag(base);
        if (tag.matched) {
            Pick p{ f, tag.season, tag.episode };
            if (p.s == 0 && folderSeason > 0) p.s = folderSeason;
            tagged.push_back(p);
        } else {
            untagged.push_back(Pick{ f, folderSeason >= 0 ? folderSeason : 1, 0 });
        }
    }
    std::map<std::pair<int, int>, Pick> chosen;
    for (const auto &p : tagged) {
        if (p.s <= 0 || p.e <= 0) continue;
        auto it = chosen.find({ p.s, p.e });
        if (it == chosen.end() || it->second.f.length < p.f.length) chosen[{ p.s, p.e }] = p;
    }
    std::map<int, int> nextEp;   // untagged files are numbered around what tagged files already hold
    for (auto p : untagged) {
        if (p.s <= 0) continue;
        int &n = nextEp[p.s];
        do { ++n; } while (chosen.count({ p.s, n }));
        p.e = n;
        chosen[{ p.s, n }] = p;
    }
    for (const auto &[k, p] : chosen) {
        char se[24];
        std::snprintf(se, sizeof se, "S%02dE%02d", p.s, p.e);
        WantedPlannedFile w;
        w.id = p.f.id; w.path = p.f.path; w.length = p.f.length; w.season = p.s; w.episode = p.e;
        // "Сезон N" — the local scan reads it like "Season N" (core/LocalMedia seasonFromFolder).
        w.dest = folder + "/\xD0\xA1\xD0\xB5\xD0\xB7\xD0\xBE\xD0\xBD " + std::to_string(p.s) + "/" + name + " " + se
               + wantedExt(p.f.path);
        out.push_back(std::move(w));
    }
    return out;
}

inline std::string wantedXmlEscape(const std::string &s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        if (c == '&') o += "&amp;";
        else if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else o += c;
    }
    return o;
}

// The movie.nfo / tvshow.nfo of a finished download (core/LocalNfo reads it back): the Russian title
// the card shows, the original one, the year, the IMDb id that merges the files into the wished card,
// and the poster as a URL (the scan proxies an http(s) <thumb> like any other cover).
inline std::string wantedNfo(bool series, const std::string &title, const std::string &origTitle, int year,
                             const std::string &tconst, const std::string &posterUrl) {
    const std::string tag = series ? "tvshow" : "movie";
    std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<" + tag + ">\n";
    if (!title.empty()) x += "  <title>" + wantedXmlEscape(title) + "</title>\n";
    if (!origTitle.empty() && origTitle != title) x += "  <originaltitle>" + wantedXmlEscape(origTitle) + "</originaltitle>\n";
    if (year > 0) x += "  <year>" + std::to_string(year) + "</year>\n";
    if (wantedIsTconst(tconst)) x += "  <uniqueid type=\"imdb\" default=\"true\">" + tconst + "</uniqueid>\n";
    if (posterUrl.rfind("http://", 0) == 0 || posterUrl.rfind("https://", 0) == 0)
        x += "  <thumb aspect=\"poster\">" + wantedXmlEscape(posterUrl) + "</thumb>\n";
    x += "</" + tag + ">\n";
    return x;
}

// The upstream image behind a poster the gateway proxies ("…/api/img?u=<percent-encoded>"), a plain
// http(s) poster as it is, "" for anything else (a /local cover, the gradient placeholder).
inline std::string wantedPosterUpstream(const std::string &poster) {
    const size_t at = poster.find("/api/img?u=");
    if (at == std::string::npos)
        return (poster.rfind("http://", 0) == 0 || poster.rfind("https://", 0) == 0) ? poster : std::string();
    std::string enc = poster.substr(at + 11);
    if (const size_t amp = enc.find('&'); amp != std::string::npos) enc.resize(amp);
    std::string out;
    for (size_t i = 0; i < enc.size(); ++i) {
        if (enc[i] == '%' && i + 2 < enc.size() && std::isxdigit(static_cast<unsigned char>(enc[i + 1]))
            && std::isxdigit(static_cast<unsigned char>(enc[i + 2]))) {
            out += static_cast<char>(std::stoi(enc.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else if (enc[i] == '+') out += ' ';
        else out += enc[i];
    }
    return (out.rfind("http://", 0) == 0 || out.rfind("https://", 0) == 0) ? out : std::string();
}

// A finished transfer is already on the destination volume in normal use.
inline void publishWantedFile(const std::filesystem::path &src, const std::filesystem::path &dst,
                              long long expectedSize, std::error_code &ec) {
    namespace fs = std::filesystem;
    const auto size = fs::file_size(src, ec);
    if (ec) return;
    if (expectedSize <= 0 || size != static_cast<std::uintmax_t>(expectedSize)) {
        ec = std::make_error_code(std::errc::io_error);
        return;
    }
    fs::create_directories(dst.parent_path(), ec);
    if (ec) return;
    fs::rename(src, dst, ec);  // atomically replace an existing file on the same volume
    if (ec != std::errc::cross_device_link) return;
    fs::path staging = dst;
    staging += ".ump-part";
    fs::copy_file(src, staging, fs::copy_options::overwrite_existing, ec);
    if (!ec && fs::file_size(staging, ec) != size && !ec)
        ec = std::make_error_code(std::errc::io_error);
    if (!ec) fs::rename(staging, dst, ec);
    if (ec) { std::error_code ignored; fs::remove(staging, ignored); }
    // The download manager removes its source after the finished job is recorded.
}

// ---- the store + downloader ---------------------------------------------------------------------

struct WantedHooks {
    // Hand a release to TorrServer: the torrent's info-hash, or nullopt (TorrServer down, a dead link).
    std::function<std::optional<std::string>(const std::string &link, const std::string &title)> addTorrent;
    // The files of an added torrent; nullopt while its metadata is still on the way.
    std::function<std::optional<std::vector<WantedSrcFile>>(const std::string &hash)> listFiles;
    std::function<std::string(const std::string &hash, int fileId, const std::string &path)> streamUrl;
    std::function<void(const std::string &hash)> dropTorrent;
    // The HDD gained a finished title: rebuild the catalog so it shows up as playable.
    std::function<void()> libraryChanged;
    // Where the catalog plays this id from right now ("" = nowhere) — a wished title umedia picked up
    // meanwhile is marked so in the list instead of being downloaded for nothing.
    std::function<std::string(const std::string &id)> sourceOf;
};

class WantedStore : public std::enable_shared_from_this<WantedStore> {
public:
    // statePath: the list (server_wanted.json). hddDir: the library root (UMP_LOCAL_MEDIA_DIR); empty =
    // the list works, downloads are refused with a reason.
    static std::shared_ptr<WantedStore> create(std::string statePath, std::string hddDir, WantedHooks hooks) {
        return std::shared_ptr<WantedStore>(new WantedStore(std::move(statePath), std::move(hddDir), std::move(hooks)));
    }
    ~WantedStore() { stopping_.store(true); }
    void shutdown() { stopping_.store(true); }

    bool hddConfigured() const { return !hdd_.empty(); }
    const std::string &hddDir() const { return hdd_; }

    // GET /api/wanted. imghost replaces "__IMGHOST__" in posters (the catalog's own placeholder).
    nlohmann::json list(const std::string &imghost, const nlohmann::json &hdd) {
        const auto dl = downloads_.load();
        const auto snapshot = dl ? dl->tryList() : std::nullopt;
        nlohmann::json out = nlohmann::json::array();
        std::lock_guard<std::mutex> lk(m_);
        if (snapshot) {
            cachedBytes_.clear();
            for (const auto &e : *snapshot) cachedBytes_[e.value("key",std::string())] = e.value("bytes",0LL);
        }
        long long reserved = 0;
        const long long now = nowMs();
        for (const auto &it : items_) {
            nlohmann::json o = nlohmann::json::object();
            for (const char *k : {"id", "imdbId", "title", "origTitle", "year", "type", "addedMs"})
                if (it.contains(k)) o[k] = it[k];
            std::string poster = it.value("poster", std::string());
            if (const size_t p = poster.find("__IMGHOST__"); p != std::string::npos) poster.replace(p, 11, imghost);
            o["poster"] = poster;
            if (hooks_.sourceOf) o["source"] = hooks_.sourceOf(it.value("id", std::string()));
            const nlohmann::json *job = it.contains("job") && it["job"].is_object() ? &it["job"] : nullptr;
            if (!job) { o["state"] = "wanted"; out.push_back(o); continue; }
            const std::string st = job->value("state", std::string("starting"));
            o["state"] = st;
            o["jobId"] = job->value("jobId",std::string());
            o["release"] = job->value("release", std::string());
            o["error"] = job->value("error", std::string());
            o["folder"] = job->value("folder", std::string());
            o["startedMs"] = job->value("startedMs", 0LL);
            if (job->contains("doneMs")) o["doneMs"] = (*job)["doneMs"];
            long long bytes = 0, total = 0;
            int nFiles = 0, nDone = 0;
            long long partial = 0;
            if (st == "review") o["plan"] = nlohmann::json::array();
            for (const auto &f : job->value("files", nlohmann::json::array())) {
                const long long size = f.value("size", 0LL);
                total += size;
                ++nFiles;
                if (st == "review") o["plan"].push_back({{"path",f.value("path",std::string())},{"size",size},
                    {"season",f.value("season",0)},{"episode",f.value("episode",0)},{"dest",f.value("dest",std::string())}});
                if (f.value("done", false)) { bytes += size; ++nDone; continue; }
                auto d = cachedBytes_.find(f.value("key",std::string()));
                if (d != cachedBytes_.end()) { const auto written = std::min(size,d->second); bytes += written; partial += written; }
            }
            o["bytes"] = bytes;
            o["total"] = total;
            o["files"] = nFiles;
            o["filesDone"] = nDone;
            o["partialBytes"] = partial;
            if (st == "downloading") reserved += std::max(0LL,total-bytes);
            o["progress"] = total > 0 ? static_cast<double>(bytes) / static_cast<double>(total) : 0.0;
            // Speed and "nothing arrives": samples of this list, kept per title in memory only.
            Rate &r = rate_[it.value("id", std::string())];
            if (r.atMs == 0 || bytes < r.bytes) { r.bytes = bytes; r.atMs = now; r.movedAtMs = now; r.bps = 0; }
            else if (now - r.atMs >= 1500) {
                r.bps = static_cast<double>(bytes - r.bytes) * 1000.0 / static_cast<double>(now - r.atMs);
                if (bytes > r.bytes) r.movedAtMs = now;
                r.bytes = bytes;
                r.atMs = now;
            }
            o["speedBps"] = st == "downloading" ? static_cast<long long>(r.bps) : 0LL;
            o["stalledMs"] = st == "downloading" ? now - r.movedAtMs : 0LL;
            out.push_back(o);
        }
        auto disk = hdd;
        disk["reservedBytes"] = reserved;
        if (disk.contains("freeBytes")) disk["freeAfterQueue"] = disk.value("freeBytes",0LL) - reserved;
        return nlohmann::json{{"items", out}, {"hdd", disk}};
    }

    bool has(const std::string &id) const {
        std::lock_guard<std::mutex> lk(m_);
        return findLocked(id) != nullptr;
    }

    // A copy of one listed title as stored (null when it is not on the list).
    nlohmann::json item(const std::string &id) const {
        std::lock_guard<std::mutex> lk(m_);
        const nlohmann::json *it = findLocked(id);
        return it ? *it : nlohmann::json(nullptr);
    }

    // Add a title (or refresh what is known about one already listed). `in`: id, title, origTitle, year,
    // type ("movie"|"series"), poster, imdbId. Returns the item; `err` set (and null returned) on bad input.
    nlohmann::json add(const nlohmann::json &in, std::string &err) {
        const std::string id = in.value("id", std::string());
        if (id.empty() || id.size() > 300) { err = "нужен id тайтла"; return nullptr; }
        std::string tconst = in.value("imdbId", std::string());
        if (!wantedIsTconst(tconst) && id.rfind("imdb_", 0) == 0) tconst = id.substr(5);
        if (!wantedIsTconst(tconst)) tconst.clear();
        const std::string title = in.value("title", std::string());
        if (title.empty() && tconst.empty()) { err = "нужно название"; return nullptr; }
        std::string type = in.value("type", std::string("movie"));
        if (type != "series") type = "movie";
        int year = 0;
        if (in.contains("year") && in["year"].is_number_integer()) year = in["year"].get<int>();
        std::lock_guard<std::mutex> lk(m_);
        nlohmann::json *cur = findLocked(id);
        if (!cur) {
            if (items_.size() >= kCap) { err = "список желаемого переполнен"; return nullptr; }
            items_.push_back(nlohmann::json{{"id", id}, {"addedMs", nowMs()}});
            cur = &items_.back();
        }
        auto setStr = [&](const char *k, const std::string &v, size_t cap) {
            if (!v.empty()) (*cur)[k] = v.size() > cap ? v.substr(0, cap) : v;
        };
        setStr("title", title.empty() ? tconst : title, 300);
        setStr("origTitle", in.value("origTitle", std::string()), 300);
        setStr("imdbId", tconst, 20);
        setStr("poster", in.value("poster", std::string()), 2000);
        (*cur)["type"] = type;
        if (year > 0) (*cur)["year"] = year;
        const nlohmann::json item = *cur;
        persistLocked();
        return item;
    }

    // Take a title off the list. A download still running is cancelled (its partials deleted); what is
    // already on the HDD stays there.
    bool remove(const std::string &id) {
        cancel(id);
        std::lock_guard<std::mutex> lk(m_);
        for (auto it = items_.begin(); it != items_.end(); ++it)
            if (it->value("id", std::string()) == id) { items_.erase(it); persistLocked(); rate_.erase(id); return true; }
        return false;
    }

    // Start fetching `link` (a candidate from /api/altsources) for a listed title. Returns false with a
    // reason in `err`; true = accepted, the work continues in the background (state "starting").
    bool startDownload(const std::string &id, const std::string &link, const std::string &release, std::string &err, bool preview = false) {
        if (!hddConfigured()) { err = "HDD-папка не настроена (UMP_LOCAL_MEDIA_DIR)"; return false; }
        if (link.empty() || link.size() > 8192) { err = "нет ссылки на раздачу"; return false; }
        {
            std::lock_guard<std::mutex> lk(m_);
            nlohmann::json *it = findLocked(id);
            if (!it) { err = "этого тайтла нет в желаемом"; return false; }
            if (it->contains("job") && (*it)["job"].is_object()) {
                const std::string st = (*it)["job"].value("state", std::string());
                if (st == "starting" || st == "downloading" || st == "paused" || st == "review") { err = "уже загружается — сначала отмените"; return false; }
            }
            static std::atomic<unsigned> sequence{0};
            const auto jobId=std::to_string(nowMs())+"-"+std::to_string(++sequence);
            (*it)["job"] = nlohmann::json{{"jobId",jobId},{"link", link}, {"release", release.substr(0, 500)},
                                          {"state", "starting"}, {"preview",preview}, {"startedMs", nowMs()},
                                          {"files", nlohmann::json::array()}};
            rate_.erase(id);
            persistLocked();
        }
        spawnStart(id);
        return true;
    }

    // Stop a download: in-flight transfers are cancelled and their partials deleted, the torrent leaves
    // TorrServer, the title goes back to plain "wanted". Episodes of a series already moved onto the HDD
    // stay there (they play). False when nothing was running for it.
    bool cancel(const std::string &id) {
        std::lock_guard publishing(publishMutex_);
        std::lock_guard control(controlMu_);
        std::vector<std::string> keys;
        std::string hash;
        {
            std::lock_guard<std::mutex> lk(m_);
            nlohmann::json *it = findLocked(id);
            if (!it || !it->contains("job") || !(*it)["job"].is_object()) return false;
            const nlohmann::json job = (*it)["job"];
            it->erase("job");
            persistLocked();
            rate_.erase(id);
            if (job.value("state", std::string()) == "done") return true;
            hash = job.value("hash", std::string());
            for (const auto &f : job.value("files", nlohmann::json::array()))
                if (!f.value("done", false)) keys.push_back(f.value("key", std::string()));
        }
        if (auto dl = downloads_.load())
            for (const auto &k : keys) if (!k.empty()) dl->remove(k);
        if (!hash.empty() && hooks_.dropTorrent) hooks_.dropTorrent(hash);
        return true;
    }

    bool pause(const std::string &id, std::string &err,const std::string &expected) {
        std::lock_guard control(controlMu_);
        std::vector<std::string> keys;
        {
            std::lock_guard lock(m_);
            auto *it = findLocked(id);
            if (!it || !it->contains("job") || (*it)["job"].value("state",std::string())!="downloading" ||
                (*it)["job"].value("jobId",std::string())!=expected) {
                err="Загрузка не выполняется"; return false;
            }
            auto &job=(*it)["job"];
            job["state"]="paused";
            for (const auto &f : job["files"]) if (!f.value("done",false)) keys.push_back(f.value("key",std::string()));
            persistLocked();
        }
        if (auto dl=downloads_.load()) for (const auto &key:keys) dl->pause(key);
        return true;
    }

    bool activate(const std::string &id, std::string &err,const std::string &expected) {
        std::lock_guard control(controlMu_);
        const auto dl=openDownloads();
        if (!dl) { err="Медиапапка недоступна"; return false; }
        std::map<std::string,long long> bytes;
        for (const auto &entry:dl->list()) bytes[entry.value("key",std::string())]=entry.value("bytes",0LL);
        const auto free=mediaFreeBytes(hdd_);
        struct Task { std::string key,url,title; };
        std::vector<Task> queue;
        {
            std::lock_guard lock(m_);
            auto *it=findLocked(id);
            if (!it || !it->contains("job")) { err="Загрузка отсутствует"; return false; }
            auto &job=(*it)["job"];
            const auto state=job.value("state",std::string());
            if ((state!="review" && state!="paused") || job.value("jobId",std::string())!=expected) { err="Состав загрузки изменился"; return false; }
            long long remaining=0;
            for (const auto &item:items_) {
                if (!item.contains("job")) continue;
                const auto &other=item["job"];
                if (item.value("id",std::string())!=id && other.value("state",std::string())!="downloading") continue;
                for (const auto &f:other.value("files",nlohmann::json::array())) {
                    if (f.value("done",false)) continue;
                    remaining+=std::max(0LL,f.value("size",0LL)-bytes[f.value("key",std::string())]);
                }
            }
            constexpr long long reserve=2LL*1024*1024*1024;
            if (free<0 || free-reserve<remaining) {
                err=free<0 ? "Не удалось проверить свободное место на HDD" : "На HDD не хватает места с учётом очереди и запаса 2 ГБ";
                return false;
            }
            for (const auto &f:job["files"]) {
                if (f.value("done",false)) continue;
                const auto key=f.value("key",std::string());
                queue.push_back({key,hooks_.streamUrl(job.value("hash",std::string()),f.value("index",0),f.value("path",std::string())),
                                 it->value("title",std::string())+" · "+f.value("dest",std::string())});
            }
            job["state"]="downloading"; job.erase("error");
            persistLocked();
        }
        for (const auto &q:queue) if (!q.url.empty()) dl->start(q.key,keyId(q.key),0,0,q.title,"torrserver",q.url,{});
        return true;
    }

    // The supervisor, every minute or so (and once at startup): a "starting" job whose worker died with
    // the previous process is started again; a file whose transfer failed (TorrServer stalls, a swarm
    // that went quiet, a gateway restart) is continued from its partial; a transfer that finished while
    // nobody moved it (a crash in between) is moved now. Torrents that are slow simply take longer —
    // nothing gives up on its own; the PC screen shows "no data for N minutes" and the owner decides.
    void tick() {
        if (stopping_.load()) return;
        const auto dl = openDownloads();
        if (!dl) return;
        struct Act { std::string id, key, status, url, hash, link, release, title; };
        std::vector<Act> acts;
        std::vector<std::string> restartStarts;
        {
            std::lock_guard<std::mutex> lk(m_);
            for (const auto &it : items_) {
                if (!it.contains("job") || !it["job"].is_object()) continue;
                const nlohmann::json &job = it["job"];
                const std::string id = it.value("id", std::string());
                const std::string st = job.value("state", std::string());
                if (st == "starting") { if (!starting_.count(id)) restartStarts.push_back(id); continue; }
                if (st != "downloading") continue;
                const std::string hash = job.value("hash", std::string());
                for (const auto &f : job.value("files", nlohmann::json::array())) {
                    if (f.value("done", false)) continue;
                    Act a;
                    a.id = id; a.key = f.value("key", std::string()); a.hash = hash;
                    a.link = job.value("link", std::string()); a.release = job.value("release", std::string());
                    a.title = it.value("title", std::string()) + " · " + f.value("dest", std::string());
                    a.url = hooks_.streamUrl ? hooks_.streamUrl(hash, f.value("index", 0), f.value("path", std::string()))
                                             : std::string();
                    acts.push_back(std::move(a));
                }
            }
        }
        for (const auto &id : restartStarts) spawnStart(id);
        std::set<std::string> readded;
        for (auto &a : acts) {
            if (stopping_.load()) return;
            a.status = dl->statusOf(a.key);
            if (a.status == "done") { fileDone(a.key); continue; }
            if (a.status != "error" && a.status != "none" && a.status != "paused") continue;   // queued / downloading
            // TorrServer forgets a torrent it was restarted without (or drops it on its own): hand it
            // the release again before asking for the bytes — adding a known torrent is a no-op.
            if (!a.hash.empty() && readded.insert(a.hash).second && hooks_.addTorrent)
                hooks_.addTorrent(a.link, a.release);
            std::lock_guard control(controlMu_);
            {
                std::lock_guard lock(m_);
                auto *it=findLocked(a.id);
                if (!it || !it->contains("job") || (*it)["job"].value("state",std::string())!="downloading" ||
                    (*it)["job"].value("hash",std::string())!=a.hash) continue;
            }
            if (!a.url.empty()) dl->start(a.key, keyId(a.key), 0, 0, a.title, "torrserver", a.url, {});
        }
    }

private:
    WantedStore(std::string statePath, std::string hddDir, WantedHooks hooks)
        : state_(std::move(statePath)), hdd_(std::move(hddDir)), hooks_(std::move(hooks)) {
        load();
    }

    // Only the supervisor and transfer workers call this. A sleeping SMB share
    // must not delay listen(), the wanted list or unrelated client requests.
    std::shared_ptr<ump::DownloadManager> openDownloads() {
        if (auto ready = downloads_.load()) return ready;
        if (hdd_.empty()) return {};
        std::lock_guard lock(openMutex_);
        if (auto ready = downloads_.load()) return ready;
        std::error_code ec;
        const auto inc = std::filesystem::path(hdd_) / ".incoming";
        std::filesystem::create_directory(inc, ec);   // never create a missing library root
        if (ec) return {};
        auto dl = std::make_shared<ump::DownloadManager>(inc.string());
        dl->setMaxActive(2);
        dl->setMaxRetries(1);
        dl->setImmutableSources(true);
        dl->setOnDone([weak = weak_from_this()](const std::string &key, const std::string &, int, int, const std::string &) {
            if (auto self = weak.lock()) self->fileDone(key);
        });
        downloads_.store(dl);
        return dl;
    }

    struct Rate { long long bytes = 0; long long atMs = 0; long long movedAtMs = 0; double bps = 0; };

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }
    // "hdd_<hash>_<n>|0|0" -> "hdd_<hash>_<n>" (the DownloadManager entry's id).
    static std::string keyId(const std::string &key) {
        const size_t bar = key.find('|');
        return bar == std::string::npos ? key : key.substr(0, bar);
    }

    nlohmann::json *findLocked(const std::string &id) {
        for (auto &it : items_) if (it.value("id", std::string()) == id) return &it;
        return nullptr;
    }
    const nlohmann::json *findLocked(const std::string &id) const {
        for (const auto &it : items_) if (it.value("id", std::string()) == id) return &it;
        return nullptr;
    }

    void load() {
        std::ifstream f(state_, std::ios::binary);
        if (!f) return;
        const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (j.is_object() && j.contains("items") && j["items"].is_array())
            for (const auto &it : j["items"])
                if (it.is_object() && !it.value("id", std::string()).empty()) items_.push_back(it);
    }
    void persistLocked() {
        const nlohmann::json doc = {{"version", 1}, {"items", items_}};
        if (!ump::writeFileAtomic(state_, doc.dump()))
            std::cerr << "warning: could not write " << state_ << " — «Желаемое» kept its previous contents" << std::endl;
    }

    void setError(const std::string &id, const std::string &msg) {
        std::lock_guard<std::mutex> lk(m_);
        nlohmann::json *it = findLocked(id);
        if (!it || !it->contains("job") || !(*it)["job"].is_object()) return;
        (*it)["job"]["state"] = "error";
        (*it)["job"]["error"] = msg;
        persistLocked();
        std::cout << "wanted: " << id << " — " << msg << std::endl;
    }

    void spawnStart(const std::string &id) {
        {
            std::lock_guard<std::mutex> lk(m_);
            // A worker is on this title already — still waiting on a release the owner has since
            // cancelled or swapped. It notices within two seconds and leaves; it then runs once more
            // for whatever the job is NOW, instead of that job sitting in "starting" until the next tick.
            if (!starting_.insert(id).second) { rerun_.insert(id); return; }
        }
        std::thread([self = shared_from_this(), id] {
            for (;;) {
                self->runStart(id);
                std::lock_guard<std::mutex> lk(self->m_);
                if (self->rerun_.erase(id) && !self->stopping_.load()) continue;
                self->starting_.erase(id);
                break;
            }
        }).detach();
    }

    // The background half of startDownload(): add the release, wait for its file list, decide which files
    // go where, check the space, and queue the transfers.
    void runStart(const std::string &id) {
        const auto dl = openDownloads();
        if (!dl) { setError(id, "Папка медиатеки недоступна"); return; }
        std::string link, release, title, origTitle, tconst, poster, jobId;
        int year = 0;
        bool series = false;
        auto stillWanted = [&](const std::string &hashToDrop) {
            std::lock_guard<std::mutex> lk(m_);
            const nlohmann::json *it = findLocked(id);
            const bool on = it && it->contains("job") && (*it)["job"].is_object()
                            && (*it)["job"].value("state", std::string()) == "starting"
                            && (*it)["job"].value("link", std::string()) == link
                            && (*it)["job"].value("jobId",std::string())==jobId;
            if (!on && !hashToDrop.empty() && hooks_.dropTorrent)
                std::thread([h = hashToDrop, drop = hooks_.dropTorrent] { drop(h); }).detach();
            return on;
        };
        {
            std::lock_guard<std::mutex> lk(m_);
            const nlohmann::json *it = findLocked(id);
            if (!it || !it->contains("job") || !(*it)["job"].is_object()) return;
            const nlohmann::json &job = (*it)["job"];
            if (job.value("state", std::string()) != "starting") return;
            link = job.value("link", std::string());
            jobId = job.value("jobId",std::string());
            release = job.value("release", std::string());
            title = it->value("title", std::string());
            origTitle = it->value("origTitle", std::string());
            tconst = it->value("imdbId", std::string());
            poster = it->value("poster", std::string());
            year = it->value("year", 0);
            series = it->value("type", std::string()) == "series";
        }
        std::optional<std::string> hash;
        for (int i = 0; i < 3 && !hash && !stopping_.load(); ++i) {
            if (i) std::this_thread::sleep_for(std::chrono::seconds(3));
            if (hooks_.addTorrent) hash = hooks_.addTorrent(link, release.empty() ? title : release);
        }
        if (stopping_.load()) return;
        if (!hash) { setError(id, "TorrServer не принял раздачу — он запущен?"); return; }
        {
            std::lock_guard<std::mutex> lk(m_);
            if (nlohmann::json *it = findLocked(id); it && it->contains("job") && (*it)["job"].is_object()) {
                (*it)["job"]["hash"] = *hash;
                persistLocked();
            }
        }
        // The file list arrives with the torrent's metadata, which a healthy swarm delivers in seconds and
        // a weak one in minutes. Four minutes, then an honest verdict the owner can act on (pick another).
        std::optional<std::vector<WantedSrcFile>> files;
        for (int i = 0; i < 120 && !stopping_.load(); ++i) {
            if (!stillWanted(*hash)) return;
            if (hooks_.listFiles) files = hooks_.listFiles(*hash);
            if (files && !files->empty()) break;
            files.reset();
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        if (stopping_.load()) return;
        if (!files) {
            setError(id, "раздача не отдала список файлов за 4 минуты — похоже, у неё нет сидов; выберите другую");
            if (hooks_.dropTorrent) hooks_.dropTorrent(*hash);
            return;
        }
        const std::string name = wantedBaseName(title, origTitle, tconst);
        const std::string folder = wantedKindFolder(series) + "/" + wantedFolder(name, year, tconst);
        const std::vector<WantedPlannedFile> plan = planWantedFiles(*files, series, folder, name, year);
        if (plan.empty()) {
            setError(id, "в раздаче нет видеофайлов");
            if (hooks_.dropTorrent) hooks_.dropTorrent(*hash);
            return;
        }
        bool preview = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            nlohmann::json *it = findLocked(id);
            if (!it || !it->contains("job") || !(*it)["job"].is_object()
                || (*it)["job"].value("state", std::string()) != "starting"
                || (*it)["job"].value("link", std::string()) != link || (*it)["job"].value("jobId",std::string())!=jobId) {
                if (hooks_.dropTorrent) std::thread([h = *hash, drop = hooks_.dropTorrent] { drop(h); }).detach();
                return;   // cancelled or replaced while we waited
            }
            nlohmann::json arr = nlohmann::json::array();
            for (const auto &p : plan) {
                const std::string key = ump::DownloadManager::key("hdd_" + *hash + "_" + std::to_string(p.id) + "_" + id + "_" + jobId, 0, 0);
                arr.push_back(nlohmann::json{{"index", p.id}, {"path", p.path}, {"size", p.length},
                                             {"dest", p.dest}, {"key", key}, {"done", false},
                                             {"season", p.season}, {"episode", p.episode}});
            }
            nlohmann::json &job = (*it)["job"];
            job["files"] = arr;
            job["folder"] = folder;
            job["name"] = name;
            preview = job.value("preview",false);
            job["state"] = "review";
            job.erase("error");
            persistLocked();
        }
        if (!preview) {
            std::string reason;
            if (!activate(id,reason,jobId)) {
                std::lock_guard lock(m_);
                auto *current=findLocked(id);
                if (current && current->contains("job") && (*current)["job"].value("state",std::string())=="review" &&
                    (*current)["job"].value("link",std::string())==link && (*current)["job"].value("jobId",std::string())==jobId) {
                    (*current)["job"]["state"]="error";
                    (*current)["job"]["error"]=reason;
                    persistLocked();
                }
            }
        }
    }

    // A transfer finished: move it from .incoming into the library; when it was the release's last one,
    // write the .nfo, let the torrent go and tell the catalog.
    void fileDone(const std::string &key) {
        std::lock_guard publishing(publishMutex_);
        const auto dl = downloads_.load();
        if (!dl) return;
        const std::string rel = dl->doneFile(key);
        if (rel.empty()) return;
        const auto src = std::filesystem::path(dl->dir()) / rel;
        std::filesystem::path dst;
        std::string id;
        long long expectedSize = 0;
        {
            std::lock_guard<std::mutex> lk(m_);
            for (auto &it : items_) {
                if (!it.contains("job") || !it["job"].is_object()) continue;
                for (auto &f : it["job"]["files"]) {
                    if (f.value("key", std::string()) != key) continue;
                    if (f.value("done", false)) return;
                    dst = std::filesystem::path(hdd_) / f.value("dest", std::string());
                    expectedSize = f.value("size", 0LL);
                    id = it.value("id", std::string());
                    break;
                }
                if (!id.empty()) break;
            }
        }
        if (id.empty()) return;   // cancelled meanwhile: the manager's own cleanup has it
        namespace fs = std::filesystem;
        std::error_code ec;
        publishWantedFile(src, dst, expectedSize, ec);
        if (ec) { setError(id, "Не удалось сохранить файл в медиатеку: " + ec.message()); return; }
        bool allDone = false;
        bool series = false;
        std::string folder, title, origTitle, tconst, poster, hash;
        int year = 0;
        {
            std::lock_guard<std::mutex> lk(m_);
            nlohmann::json *it = findLocked(id);
            if (!it || !it->contains("job") || !(*it)["job"].is_object()) return;
            nlohmann::json &job = (*it)["job"];
            allDone = true;
            for (auto &f : job["files"]) {
                if (f.value("key", std::string()) == key) f["done"] = true;
                if (!f.value("done", false)) allDone = false;
            }
            if (allDone) {
                job["state"] = "done";
                job["doneMs"] = nowMs();
                folder = job.value("folder", std::string());
                hash = job.value("hash", std::string());
                title = it->value("title", std::string());
                origTitle = it->value("origTitle", std::string());
                tconst = it->value("imdbId", std::string());
                poster = it->value("poster", std::string());
                year = it->value("year", 0);
                series = it->value("type", std::string()) == "series";
            }
            persistLocked();
        }
        std::cout << "wanted: " << id << " — on the HDD: " << dst << std::endl;
        dl->remove(key);
        if (!allDone) return;
        if (!folder.empty()) {
            const fs::path nfo = fs::path(hdd_) / folder / (series ? "tvshow.nfo" : "movie.nfo");
            std::ofstream f(nfo, std::ios::binary | std::ios::trunc);
            if (f) f << wantedNfo(series, title, origTitle, year, tconst, wantedPosterUpstream(poster));
        }
        if (!hash.empty() && hooks_.dropTorrent) hooks_.dropTorrent(hash);
        std::cout << "wanted: " << id << " finished — rebuilding the catalog" << std::endl;
        if (hooks_.libraryChanged) hooks_.libraryChanged();
    }

    static constexpr size_t kCap = 500;

    std::string state_;
    std::string hdd_;
    WantedHooks hooks_;
    std::atomic<std::shared_ptr<ump::DownloadManager>> downloads_;
    std::mutex openMutex_, publishMutex_, controlMu_;
    std::map<std::string,long long> cachedBytes_;
    mutable std::mutex m_;
    nlohmann::json items_ = nlohmann::json::array();
    std::map<std::string, Rate> rate_;   // per title id, runtime only (guarded by m_)
    std::set<std::string> starting_;     // ids with a runStart() worker alive (guarded by m_)
    std::set<std::string> rerun_;        // …and those whose job changed under that worker (guarded by m_)
    std::atomic<bool> stopping_{false};
};

} // namespace umpgw
