#pragma once
// Per-episode metadata for the gateway: RU episode names + TMDB still frames, fetched on demand.
//
// WHY THIS EXISTS (covers-map report, 2026-09-23)
// -----------------------------------------------
// Episode rows got real names and unique frames only from data/episode_map.json — an OFFLINE file of
// the ~100 IMDb-chart series, built by hand with tools/build_episode_map.py and read ONCE per process
// (`static const json`). Everything the user actually watches from search sat outside it: on the day
// this was written all five series in «Продолжить» (Сверхъестественное, Отчаянные домохозяйки,
// Бункер/Укрытие, Похищенная, Анатомия страсти) showed umedia's own labels ("Сверхъестественное
// s09e01 LostFilm") and the show poster on every episode of the title page, and three of them had no
// frame or name on their continue cards either. Two separate losses stacked up:
//   1. the data: a series outside the file had nothing, and nothing could ever add it at runtime;
//   2. the identity: a series opened from search is keyed by a bare umedia `cat_id=` ref, and the
//      tconst that would have found its data was dropped on the way (the client never sent it for a
//      continue card, and the gateway "can't derive it from a raw cat_id ref").
// This header fixes both on the gateway, which is the one place that has a working route to TMDB:
//   * TconstResolver — ref / (title, original title, year) -> IMDb tconst, against the full IMDb
//     series index, tolerant of umedia's "RU / RU" double titles and of same-named remakes;
//   * EpisodeMetaStore — the offline file as a SEED, plus a runtime cache (episode_meta.json next to
//     the other gateway caches) that it fills through the TMDB relay on demand: synchronously (under
//     a small budget) for the season the user opened, in the background for everything else;
//   * imageFetchLegs — which hosts may serve a TMDB image URL, relay first.
//
// No Qt, header-only, no main.cpp state: the unit tests (tests/test_episode_meta.cpp) drive all three
// with a fake IHttpClient.
#include <nlohmann/json.hpp>

#include "AtomicFile.h"
#include "JsonFile.h"
#include "Tmdb.h"
#include "ports/IHttpClient.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace umpgw {

using json = nlohmann::json;

// ---- text identity helpers (shared with server/main.cpp) --------------------------------------

// Fuzzy-match normalizer for the series indexes (mirrors core/Catalog.cpp's lookupNorm, which is
// file-local there): ASCII + Cyrillic case-fold, "&"->"and", punctuation->space, whitespace
// collapse, PLUS typo tolerance — ё->е and drop ъ/ь, which users routinely omit
// ("сверхестественное" == "Сверхъестественное").
inline std::string lookupNorm(const std::string &s) {
    std::string a; a.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '&') { a += " and "; ++i; continue; }
        if (c < 0x80) {
            char lc = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : static_cast<char>(c);
            bool keep = (lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9');
            a.push_back(keep ? lc : ' '); ++i; continue;
        }
        if (c >= 0xD0 && c <= 0xD3 && i + 1 < s.size()) {
            unsigned char d = static_cast<unsigned char>(s[i + 1]);
            if (d >= 0x80 && d <= 0xBF) {
                int cp = ((c & 0x1F) << 6) | (d & 0x3F);
                if      (cp >= 0x0400 && cp <= 0x040F) cp += 0x50;
                else if (cp >= 0x0410 && cp <= 0x042F) cp += 0x20;
                else if (((cp >= 0x0460 && cp <= 0x0481) || (cp >= 0x048A && cp <= 0x04BF) ||
                          (cp >= 0x04D0 && cp <= 0x04FF)) && (cp & 1) == 0) cp += 1;
                if (cp == 0x0451) cp = 0x0435;                         // ё -> е
                if (cp == 0x044A || cp == 0x044C) { i += 2; continue; } // drop ъ / ь
                a.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                a.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                i += 2; continue;
            }
        }
        a.push_back(static_cast<char>(c)); ++i;
    }
    std::string r; r.reserve(a.size()); bool ws = false;
    for (char ch : a) { if (ch == ' ') { if (!ws && !r.empty()) r.push_back(' '); ws = true; } else { r.push_back(ch); ws = false; } }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r;
}

// Stable identity of a umedia listing URL: the cat_id number. The site renamed its playlist
// endpoint (serials.php -> search.php) between crawls, so any exact-URL comparison between a
// STORED ref (watch progress keyed years ago) and a FRESHLY crawled one silently stopped matching —
// continue-watching cards lost their titles and the IMDb search lost its "playable on umedia" flag.
// Compare listings by this key, never by the full URL. Empty when the URL carries no cat_id.
inline std::string umediaCatKey(const std::string &url) {
    const auto p = url.find("cat_id=");
    if (p == std::string::npos) return {};
    std::string id;
    for (size_t i = p + 7; i < url.size() && std::isdigit(static_cast<unsigned char>(url[i])); ++i)
        id.push_back(url[i]);
    return id;
}
// True when two umedia refs point at the same listing: same cat_id, or (for URLs without one)
// exact equality — the old behaviour, kept as the fallback.
inline bool sameUmediaRef(const std::string &a, const std::string &b) {
    const std::string ka = umediaCatKey(a);
    return !ka.empty() ? ka == umediaCatKey(b) : a == b;
}

// "tt" + digits. Every entry point that takes a tconst from a client validates with this: the store
// keys its cache file by it, and a garbage key there would be written to disk forever.
inline bool isTconst(const std::string &s) {
    if (s.size() < 4 || s.size() > 14 || s[0] != 't' || s[1] != 't') return false;
    for (size_t i = 2; i < s.size(); ++i)
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    return true;
}

// umedia titles a series by BOTH its release names, slash-joined: «Бункер / Укрытие» (Silo),
// «Анатомия страсти / Анатомия Грей» (Grey's Anatomy). IMDb's Russian title is one of the halves, so
// the whole string never matched anything. The trimmed, non-empty '/'-separated parts.
inline std::vector<std::string> titleParts(const std::string &t) {
    std::vector<std::string> out;
    if (t.find('/') == std::string::npos) return out;
    std::string cur;
    auto flush = [&] {
        size_t b = cur.find_first_not_of(" \t"), e = cur.find_last_not_of(" \t");
        if (b != std::string::npos) out.push_back(cur.substr(b, e - b + 1));
        cur.clear();
    };
    for (char c : t) { if (c == '/') flush(); else cur += c; }
    flush();
    return out;
}

// ---- TconstResolver ---------------------------------------------------------------------------

struct ImdbSeriesKey { std::string tconst, title, orig; int year = 0; };

// One row of the IMDb series index (server/ImdbSeriesIndex.h) as it is held in memory: its bytes lie back to
// back in one arena from `base` — tconst, title, orig, genres, norm — and norm is lookupNorm(title)
// [+ ' ' + lookupNorm(orig)], its first part normTitleLen long. 28 bytes a row (perf 03.11.2026, G8: the
// index had 56-byte rows and the resolver its own 36-byte copy of each; now both read these).
#pragma pack(push, 4)
struct ImdbPackedRow {
    uint32_t base = 0;
    uint16_t len[5] = {0, 0, 0, 0, 0};   // tconst, title, orig, genres, norm
    uint16_t normTitleLen = 0;
    int32_t year = 0;
    double rating = 0;
    uint32_t off(int f) const {
        uint32_t o = base;
        for (int k = 0; k < f; ++k) o += len[k];
        return o;
    }
};
#pragma pack(pop)
// `country` is umedia's production-country line («Россия», «Россия, Украина», «США») — see forTitle.
struct CrawlSeriesKey { std::string ref, title, orig, poster; int year = 0; std::string country; };

// ---- transliteration similarity (the resolver's check on a Russian-made show) ------------------

// lookupNorm, then Cyrillic -> Latin in the everyday passport/GOST style IMDb uses for the original
// titles of Russian/Ukrainian shows («Реальные пацаны» -> "realnye patsany", IMDb: "Realnye patsany").
// Anything else stays as its code point. Code points, not bytes, so an accented original title
// ("Shâman Kingu") counts one letter per letter in the ratio below.
inline std::u32string translitNorm(const std::string &s) {
    const std::string n = lookupNorm(s);
    std::u32string out;
    out.reserve(n.size());
    for (size_t i = 0; i < n.size();) {
        const unsigned char c = static_cast<unsigned char>(n[i]);
        char32_t cp = c;
        size_t len = 1;
        if (c >= 0xF0 && i + 3 < n.size()) { cp = ((c & 0x07u) << 18) | ((n[i + 1] & 0x3Fu) << 12) | ((n[i + 2] & 0x3Fu) << 6) | (n[i + 3] & 0x3Fu); len = 4; }
        else if (c >= 0xE0 && i + 2 < n.size()) { cp = ((c & 0x0Fu) << 12) | ((n[i + 1] & 0x3Fu) << 6) | (n[i + 2] & 0x3Fu); len = 3; }
        else if (c >= 0xC0 && i + 1 < n.size()) { cp = ((c & 0x1Fu) << 6) | (n[i + 1] & 0x3Fu); len = 2; }
        i += len;
        const char *lat = nullptr;
        if (cp >= 0x0430 && cp <= 0x044F) {   // а..я (lookupNorm already lowered them, ё->е, dropped ъ/ь)
            static const char *const kRu[32] = {"a", "b", "v", "g", "d", "e", "zh", "z", "i", "y", "k", "l", "m", "n", "o", "p",
                                                "r", "s", "t", "u", "f", "kh", "ts", "ch", "sh", "shch", "", "y", "", "e", "yu", "ya"};
            lat = kRu[cp - 0x0430];
        } else if (cp == 0x0456) lat = "i";    // і
        else if (cp == 0x0457) lat = "yi";     // ї
        else if (cp == 0x0454) lat = "ye";     // є
        else if (cp == 0x0491) lat = "g";      // ґ
        else if (cp == 0x045E) lat = "u";      // ў
        if (lat) { for (const char *p = lat; *p; ++p) out.push_back(static_cast<char32_t>(*p)); }
        else out.push_back(cp);
    }
    return out;
}

// Ratcliff/Obershelp similarity, 2·M / (|a| + |b|) — what Python's difflib.SequenceMatcher.ratio()
// computes for short strings (the verification of the rule below was run with difflib). Titles are
// a few dozen letters, so the plain O(n·m) longest-block search is fine.
inline double similarityRatio(const std::u32string &a, const std::u32string &b) {
    if (a.empty() && b.empty()) return 1.0;
    std::function<size_t(size_t, size_t, size_t, size_t)> matched = [&](size_t a0, size_t a1, size_t b0, size_t b1) -> size_t {
        if (a0 >= a1 || b0 >= b1) return 0;
        // Longest common block; ties -> earliest in a, then earliest in b (difflib's rule).
        size_t bi = 0, bj = 0, bk = 0;
        std::vector<size_t> prev(b1 - b0 + 1, 0), cur(b1 - b0 + 1, 0);
        for (size_t i = a0; i < a1; ++i) {
            std::fill(cur.begin(), cur.end(), 0);
            for (size_t j = b0; j < b1; ++j)
                if (a[i] == b[j]) {
                    const size_t k = prev[j - b0] + 1;
                    cur[j - b0 + 1] = k;
                    if (k > bk) { bk = k; bi = i + 1 - k; bj = j + 1 - k; }
                }
            prev.swap(cur);
        }
        if (!bk) return 0;
        return bk + matched(a0, bi, b0, bj) + matched(bi + bk, a1, bj + bk, b1);
    };
    return 2.0 * static_cast<double>(matched(0, a.size(), 0, b.size())) / static_cast<double>(a.size() + b.size());
}

// umedia's country line names a Russian/post-Soviet production (the rule in forTitle applies).
inline bool isRuMadeCountry(const std::string &country) {
    for (const char *c : {"Россия", "Украина", "СССР", "Беларусь", "Казахстан"})
        if (country.find(c) != std::string::npos) return true;
    return false;
}

// ref -> crawl record -> tconst, or (title, original title, year) -> tconst, against the full IMDb
// series index (data/series_index.json, ~59k rows, pre-sorted by votes). Exact normalized-name hits
// only — a wrong episode frame is worse than the show-poster fallback — but on EVERY name umedia
// gives us: the whole RU title, each '/'-separated half of it, and the original title (the previous
// matcher tried the whole RU title only, which is why «Бункер / Укрытие» and «Анатомия страсти /
// Анатомия Грей» never resolved even though the IMDb index has both). Namesakes are chosen by YEAR,
// same rule as every other matcher in this gateway (episode-metadata-pipeline): a candidate whose year
// differs by more than one from a known year is not a candidate at all (the 2005 «Аватар: Легенда об
// Аанге» cartoon vs the 2024 Netflix remake), and among the rest the one matching on more names wins,
// then the closer year, then the more-voted (index order). Two refusals on top (review 2026-09-23,
// replayed on the live crawl index — 4890 series — against the IMDb index), because a namesake's
// names and frames on a show are worse than its poster, and a client keeps whatever tconst it gets:
//   * a win on ONE '/'-half of the RU title alone, when the original title names a real IMDb series
//     the winner is not: «Побег / Побег из тюрьмы» (orig "Prison Break", 2011) otherwise went to the
//     2010 Russian «Побег» (Pobeg) — the real Prison Break (2005) is outside the year window;
//   * a Russian-made show (umedia's country line) with no original title keeps only candidates whose
//     IMDb original title is empty or reads as a transliteration of the RU title (or a half of it), and
//     refuses an exact tie: «Реальные пацаны» went to the more-voted «Blue Mountain State» (IMDb's RU
//     title for it), «Мост» 2017 to «The Bridge», «Волк» to «Lang dianxia» — ~57 such foreign guesses;
//     now 6 resolve to the right Russian show and the rest to "" (the show poster).
// No global "tie -> refuse" rule: «Ваша честь» / "Your Honor" and «Зорро» 2024 are same-year namesakes
// that the original title already tells apart correctly.
// Thread-safe: rebuilt wholesale by setImdb / setCrawl (the crawl index is replaced at runtime),
// read by request handlers and the catalog build.
class TconstResolver {
public:
    void setImdb(const std::vector<ImdbSeriesKey> &rows) {
        setImdbRows(rows.size(), [&rows](size_t i) -> const ImdbSeriesKey & { return rows[i]; });
    }
    // The same from any row source with .tconst/.title/.orig (strings or string_views) and .year — the
    // gateway hands its compact series index (server/ImdbSeriesIndex.h) without building ImdbSeriesKeys.
    template <class RowAt> void setImdbRows(size_t n, RowAt rowAt) {
        // Compact (perf 03.11.2026, G8): ~59k rows were three std::strings each plus a hash map of ~100k
        // name keys to row lists, ~22 MB. Now one arena with the tconst, both titles and both lookupNorm
        // keys, fixed-size rows, and the name index as a sorted (hash of the key, row) array — a lookup
        // takes the rows of that hash whose RU or original key IS the key, so it answers exactly what the
        // map did: the rows, in row order, whose lookupNorm(title) or lookupNorm(orig) equals the key.
        ImdbTable t;
        t.rows.reserve(n);
        size_t bytes = 0;
        for (size_t i = 0; i < n; ++i) {
            const auto &r = rowAt(i);
            bytes += std::string_view(r.tconst).size() + 2 * (std::string_view(r.title).size() + std::string_view(r.orig).size());
        }
        t.arena.reserve(bytes);
        for (uint32_t i = 0; i < n; ++i) {
            const auto &r = rowAt(i);
            const std::string a = lookupNorm(std::string(r.title)), b = lookupNorm(std::string(r.orig));
            ImdbRow row{};
            row.tconst = t.put(r.tconst);
            row.orig = t.put(r.orig);
            row.normTitle = t.put(a);
            row.normOrig = t.put(b);
            row.year = r.year;
            t.rows.push_back(row);
            if (!a.empty()) t.byNorm.push_back({normHash(a), i});
            if (!b.empty() && b != a) t.byNorm.push_back({normHash(b), i});
        }
        std::sort(t.byNorm.begin(), t.byNorm.end());
        std::lock_guard<std::mutex> lk(mu_);
        imdb_ = std::move(t);
    }
    // The rows of the gateway's IMDb series index themselves (server/ImdbSeriesIndex.h: tconst, original title
    // and both lookupNorm keys are in its arena): the resolver reads them in place instead of copying them
    // (perf 03.11.2026, G8) and holds only its name index. Same answers as setImdb.
    void setImdbShared(std::shared_ptr<const std::string> arena, std::shared_ptr<const std::vector<ImdbPackedRow>> rows) {
        ImdbTable t;
        t.shared = std::move(arena);
        t.packed = std::move(rows);
        const size_t n = t.packed ? t.packed->size() : 0;
        t.byNorm.reserve(n + n / 2);
        for (uint32_t i = 0; i < n; ++i) {
            const std::string_view a = t.normTitle(i), b = t.normOrig(i);
            if (!a.empty()) t.byNorm.push_back({normHash(a), i});
            if (!b.empty() && b != a) t.byNorm.push_back({normHash(b), i});
        }
        std::sort(t.byNorm.begin(), t.byNorm.end());
        t.byNorm.shrink_to_fit();
        std::lock_guard<std::mutex> lk(mu_);
        imdb_ = std::move(t);
    }
    void setCrawl(const std::vector<CrawlSeriesKey> &rows) { setCrawl(std::vector<CrawlSeriesKey>(rows)); }
    // The same, taking the rows over instead of copying them (the gateway's ~4.9k, perf 03.11.2026).
    void setCrawl(std::vector<CrawlSeriesKey> &&rows) {
        std::unordered_map<std::string, CrawlSeriesKey> byCat, byRef;
        for (auto &r : rows) {
            if (r.ref.empty()) continue;
            const std::string k = umediaCatKey(r.ref);
            if (!k.empty()) byCat.emplace(k, std::move(r));
            else { std::string ref = r.ref; byRef.emplace(std::move(ref), std::move(r)); }
        }
        std::lock_guard<std::mutex> lk(mu_);
        crawlByCat_ = std::move(byCat);
        crawlByRef_ = std::move(byRef);
    }
    size_t imdbSize() const { std::lock_guard<std::mutex> lk(mu_); return imdb_.size(); }
    size_t crawlSize() const { std::lock_guard<std::mutex> lk(mu_); return crawlByCat_.size() + crawlByRef_.size(); }

    // The crawl-index record for a umedia ref (matched by cat_id, see sameUmediaRef).
    bool crawlRecord(const std::string &ref, CrawlSeriesKey &out) const {
        std::lock_guard<std::mutex> lk(mu_);
        return crawlRecordLocked(ref, out);
    }

    std::string forRef(const std::string &ref) const {
        std::lock_guard<std::mutex> lk(mu_);
        CrawlSeriesKey r;
        if (!crawlRecordLocked(ref, r)) return {};
        return forTitleLocked(r.title, r.orig, r.year, r.country);
    }

    // `country`: umedia's production-country line when known ("" = unknown — the Russian-made rule
    // above stays off).
    std::string forTitle(const std::string &title, const std::string &orig, int year,
                         const std::string &country = std::string()) const {
        std::lock_guard<std::mutex> lk(mu_);
        return forTitleLocked(title, orig, year, country);
    }

private:
    mutable std::mutex mu_;
    struct Span { uint32_t off = 0, len = 0; };
    struct ImdbRow { Span tconst, orig, normTitle, normOrig; int year = 0; };
    // A name key's hash and a row filed under it; sorted by (hash, row). 32 bits of hash are plenty: a lookup
    // compares the keys themselves, a collision only costs that comparison.
    struct NormRef {
        uint32_t hash, row;
        bool operator<(const NormRef &o) const { return hash != o.hash ? hash < o.hash : row < o.row; }
    };
    struct ImdbTable {
        std::string arena;                               // own bytes and rows (setImdb / setImdbRows)…
        std::vector<ImdbRow> rows;
        std::shared_ptr<const std::string> shared;       // …or the index's (setImdbShared)
        std::shared_ptr<const std::vector<ImdbPackedRow>> packed;
        std::vector<NormRef> byNorm;                     // RU or original title key -> rows
        Span put(std::string_view v) {
            Span sp{static_cast<uint32_t>(arena.size()), static_cast<uint32_t>(v.size())};
            arena += v;
            return sp;
        }
        std::string_view at(Span sp) const { return std::string_view(arena.data() + sp.off, sp.len); }
        std::string_view field(uint32_t i, int f) const {
            const ImdbPackedRow &r = (*packed)[i];
            return std::string_view(shared->data() + r.off(f), r.len[f]);
        }
        size_t size() const { return packed ? packed->size() : rows.size(); }
        std::string_view tconst(uint32_t i) const { return packed ? field(i, 0) : at(rows[i].tconst); }
        std::string_view orig(uint32_t i) const { return packed ? field(i, 2) : at(rows[i].orig); }
        std::string_view normTitle(uint32_t i) const {
            if (!packed) return at(rows[i].normTitle);
            return field(i, 4).substr(0, (*packed)[i].normTitleLen);
        }
        std::string_view normOrig(uint32_t i) const {
            if (!packed) return at(rows[i].normOrig);
            const std::string_view n = field(i, 4);
            const size_t nt = (*packed)[i].normTitleLen;
            return n.size() > nt ? n.substr(nt + 1) : std::string_view();
        }
        int year(uint32_t i) const { return packed ? (*packed)[i].year : rows[i].year; }
        // The rows filed under `key`, in row order (what the old map's vector held).
        template <class F> void eachRow(const std::string &key, F &&f) const {
            if (key.empty()) return;   // the map never held an empty key
            const uint32_t h = normHash(key);
            auto it = std::lower_bound(byNorm.begin(), byNorm.end(), NormRef{h, 0});
            for (; it != byNorm.end() && it->hash == h; ++it)
                if (normTitle(it->row) == key || normOrig(it->row) == key) f(it->row);
        }
        bool hasKey(const std::string &key) const {
            bool found = false;
            eachRow(key, [&](uint32_t) { found = true; });
            return found;
        }
    };
    static uint32_t normHash(std::string_view k) {   // FNV-1a 64, folded
        uint64_t h = 1469598103934665603ULL;
        for (unsigned char c : k) { h ^= c; h *= 1099511628211ULL; }
        return static_cast<uint32_t>(h ^ (h >> 32));
    }
    ImdbTable imdb_;
    std::unordered_map<std::string, CrawlSeriesKey> crawlByCat_, crawlByRef_;

    bool crawlRecordLocked(const std::string &ref, CrawlSeriesKey &out) const {
        const std::string k = umediaCatKey(ref);
        if (!k.empty()) {
            auto it = crawlByCat_.find(k);
            if (it == crawlByCat_.end()) return false;
            out = it->second;
            return true;
        }
        auto it = crawlByRef_.find(ref);
        if (it == crawlByRef_.end()) return false;
        out = it->second;
        return true;
    }

    std::string forTitleLocked(const std::string &title, const std::string &orig, int year,
                               const std::string &country) const {
        if (imdb_.size() == 0) return {};
        // Weighted name evidence: a whole-title hit counts more than a hit on one half of a slash
        // title, and a hit on the ORIGINAL title (umedia copies it from the release, so it is the
        // most exact thing we have) counts as much as the whole RU title.
        // (row, slot) -> the best weight seen in that slot; slot 0 = the RU title, 1 = the original.
        // Per slot, not per key: the whole RU title and one of its halves are the same evidence.
        std::unordered_map<uint64_t, int> best;
        auto add = [&](const std::string &norm, int weight, int slot) {
            if (norm.size() < 3) return;              // "1", "он": too short to identify a show
            imdb_.eachRow(norm, [&](uint32_t i) {
                int &b = best[static_cast<uint64_t>(i) * 2u + static_cast<uint64_t>(slot)];
                b = std::max(b, weight);
            });
        };
        add(lookupNorm(title), 2, 0);
        for (const auto &p : titleParts(title)) add(lookupNorm(p), 1, 0);
        add(lookupNorm(orig), 2, 1);
        for (const auto &p : titleParts(orig)) add(lookupNorm(p), 1, 1);
        std::unordered_map<uint32_t, int> score;
        for (const auto &[key, w] : best) score[static_cast<uint32_t>(key / 2u)] += w;

        // A Russian-made show that umedia gives no original title: its RU title is also IMDb's RU
        // title for every foreign show dubbed under the same name, so a candidate must look like THIS
        // show — an IMDb original title that is empty or a transliteration of the RU name (or of one
        // of its '/' halves; ratio >= 0.6 absorbs the spelling variants of transliteration).
        const bool ruMade = orig.empty() && isRuMadeCountry(country);
        std::vector<std::u32string> ruNames;
        if (ruMade) {
            ruNames.push_back(translitNorm(title));
            for (const auto &p : titleParts(title)) ruNames.push_back(translitNorm(p));
        }
        auto looksLikeRuName = [&](const std::string &imdbOrig) {
            if (imdbOrig.empty()) return true;
            const std::u32string io = translitNorm(imdbOrig);
            for (const auto &n : ruNames)
                if (similarityRatio(n, io) >= 0.6) return true;
            return false;
        };

        long bestRow = -1; int bestScore = 0, bestDist = 0;
        bool tie = false;                              // the runner-up equals the winner on (score, dist)
        for (const auto &[row, sc] : score) {
            const int ry = imdb_.year(row);
            int dist = 2;                              // unknown year on either side
            if (year > 0 && ry > 0) {
                dist = std::abs(ry - year);
                if (dist > 1) continue;                // a same-named remake/adaptation — not this show
            }
            if (ruMade && !looksLikeRuName(std::string(imdb_.orig(row)))) continue;
            const bool better = bestRow < 0 || sc > bestScore
                             || (sc == bestScore && dist < bestDist)
                             || (sc == bestScore && dist == bestDist && static_cast<long>(row) < bestRow);
            if (better) {
                tie = bestRow >= 0 && sc == bestScore && dist == bestDist;
                bestRow = row; bestScore = sc; bestDist = dist;
            } else if (sc == bestScore && dist == bestDist) {
                tie = true;
            }
        }
        if (bestRow < 0) return {};
        // Won on one '/'-half of the RU title alone (score 1, nothing from the original title), while
        // the original title is itself the name of an IMDb series: that series is the show (outside
        // the year window, or not indexed under this year), and a half-title namesake is not enough.
        // Not the broader "must match the original title" — IMDb spells some originals differently
        // ("Shâman Kingu" vs umedia's "Shaman Kingu") and those still resolve on the whole RU title.
        if (!orig.empty() && bestScore <= 1) {
            auto ob = best.find(static_cast<uint64_t>(bestRow) * 2u + 1u);
            const bool origHit = ob != best.end() && ob->second > 0;
            if (!origHit && imdb_.hasKey(lookupNorm(orig))) return {};
        }
        if (ruMade && tie) return {};                  // two such shows, nothing to tell them apart
        return std::string(imdb_.tconst(static_cast<uint32_t>(bestRow)));
    }
};

// ---- EpisodeMetaStore -------------------------------------------------------------------------

// tconst -> { tmdbId, seasons: { "<n>": [ {n, name, still} ] } } — the seed's shape (episode_map.json),
// which the runtime cache (episode_meta.json) shares so tools can read either. The cache adds:
//   "fetched": { "<n>": epochMs }   when each season was last fetched from TMDB
//   "checkedAt": epochMs            when the series header (status/number of seasons) was last read,
//                                   or — with tmdbId 0 — when TMDB last said it has no such series
//   "status", "numSeasons"          TMDB's series status / season count at checkedAt
// Reads merge the two per EPISODE: the cache's non-empty name/still win, the seed fills the rest, so
// a fetch can only ADD (TMDB answering "Эпизод 3" where the seed had a real name keeps the name).
//
// Network discipline, all measured against what went wrong with the earlier covers work
// (covers-regression-root-cause: a TRANSIENT failure must never be remembered as permanent):
//   * a definitive "TMDB has no such series" is cached for 30 days (negativeTtlMs) — definitive means
//     TMDB's own answer: /find's 200 with no tv_results, or a 404 carrying TMDB's JSON error body. A
//     bare/HTML 404 (the relay's nginx on a wrong or rotated token) is a failure (core/Tmdb apiGet);
//   * a transient failure (network, 5xx, 429, a non-JSON 200, a non-TMDB 404) is NOT written anywhere; it puts that
//     tconst on a 10-minute in-memory back-off, and three in a row trip a short global pause so a
//     dead relay costs one timeout per couple of minutes rather than one per request;
//   * concurrent asks for the same (tconst, season) share ONE fetch (in-flight dedupe);
//   * freshness: a stored season with holes (an episode without a name or a still, or fewer episodes
//     than the source lists) is re-fetched after staleMs (3 days) — the normal state of an airing
//     season — or endedStaleMs (30 days) once TMDB calls the series Ended/Canceled.
class EpisodeMetaStore {
public:
    enum class Outcome { Ok, NotFound, Transient, Pending, Unavailable };

    struct Options {
        std::string cachePath;                    // runtime cache file; "" = memory only
        std::vector<std::string> seedPaths;       // the first one that OPENS is the seed
        int workers = 2;
        long long negativeTtlMs = 30LL * 24 * 3600 * 1000;
        long long backoffMs     = 10LL * 60 * 1000;
        long long pauseMs       = 2LL * 60 * 1000;    // global pause after kTripAfter transients in a row
        long long staleMs       = 3LL * 24 * 3600 * 1000;
        long long endedStaleMs  = 30LL * 24 * 3600 * 1000;
        long long persistEveryMs = 5000;          // debounce for the cache write during a bulk fill
        std::string language = "ru-RU";
        std::function<long long()> now;           // test hook; default = wall clock (epoch ms)
        bool log = true;
    };

    EpisodeMetaStore(Options o, const ump::Tmdb *tmdb) : o_(std::move(o)), tmdb_(tmdb) {
        if (!o_.now)
            o_.now = [] {
                return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
            };
        for (const auto &c : o_.seedPaths) {
            std::string text;
            if (!readFileText(c, text)) continue;
            // Each series kept as its JSON text, split into seasons the first time it is asked about
            // (seedLocked) — the start parses none of it.
            std::unordered_map<std::string, std::string> series;
            if (TopObjectSplitter::split(text, series)) {
                seedPath_ = c;
                for (auto &[tc, body] : series) seed_[tc].text = std::move(body);
            }
            break;   // first candidate that OPENS decides (an unparsable file must not fall through)
        }
        if (!o_.cachePath.empty()) {
            bool opened = false;
            json j = parseJsonFile(o_.cachePath, &opened);
            if (opened) {
                if (j.is_object()) cache_ = std::move(j);
                else if (o_.log)
                    std::cerr << "warning: " << o_.cachePath << " is unreadable — episode metadata will be "
                                 "re-fetched (the seed still serves)" << std::endl;
            }
        }
        if (canFetch())
            for (int i = 0; i < std::max(1, o_.workers); ++i)
                // Worker 0 serves ONLY the fast lane when there is more than one: a whole-series fill
                // (One Piece: a header + two fat 20-season appends) can take seconds, and the season a
                // user has just opened must not queue behind a catalog-wide background pass.
                workers_.emplace_back([this, i] { workerLoop(/*fgOnly=*/i == 0 && o_.workers > 1); });
    }
    ~EpisodeMetaStore() { stop(); }
    EpisodeMetaStore(const EpisodeMetaStore &) = delete;
    EpisodeMetaStore &operator=(const EpisodeMetaStore &) = delete;

    // Stop the workers (a fetch in progress finishes first — bounded by the client's read timeout),
    // fail every queued ask with Unavailable, and write what we have.
    void stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stopped_) return;
            stopped_ = true;
        }
        cv_.notify_all();
        for (auto &t : workers_) if (t.joinable()) t.join();
        workers_.clear();
        std::deque<Job> left;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto &j : fg_) left.push_back(std::move(j));
            for (auto &j : bg_) left.push_back(std::move(j));
            fg_.clear(); bg_.clear(); inflight_.clear();
        }
        for (auto &j : left) j.promise->set_value(Outcome::Unavailable);
        flush();
    }

    bool canFetch() const { return tmdb_ && tmdb_->enabled(); }
    const std::string &seedPath() const { return seedPath_; }

    // ---- reads (never touch the network) ----

    // The merged season as [{n, name, still}] sorted by n; an empty array when nothing is known.
    json season(const std::string &tc, int s) const {
        std::lock_guard<std::mutex> lk(mu_);
        json rows = seasonRefLocked(tc, s);
        for (auto &row : rows) row.erase("fallbackName");
        return rows;
    }
    bool episode(const std::string &tc, int s, int e, std::string &name, std::string &still) const {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto &ep : seasonRefLocked(tc, s))
            if (ep.value("n", -1) == e) {
                name = ep.value("name", std::string());
                still = ep.value("still", std::string());
                return !name.empty() || !still.empty();
            }
        return false;
    }
    int tmdbIdOf(const std::string &tc) const {
        std::lock_guard<std::mutex> lk(mu_);
        return tmdbIdLocked(tc);
    }
    // Would ensure()/ensureAsync() go to the network for this ask right now?
    bool needs(const std::string &tc, int s, int wantMaxEp = 0) const {
        std::lock_guard<std::mutex> lk(mu_);
        return needsLocked(tc, s, wantMaxEp, o_.now());
    }
    uint64_t generation() const { return gen_.load(); }

    json stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        int neg = 0, pos = 0;
        for (const auto &[k, v] : cache_.items()) {
            (void)k;
            if (v.is_object() && v.value("tmdbId", -1) == 0) ++neg; else ++pos;
        }
        return json{{"relay", canFetch()}, {"seed", seed_.size()}, {"seedPath", seedPath_},
                    {"cached", pos}, {"negative", neg}, {"queued", fg_.size() + bg_.size()},
                    {"inflight", inflight_.size()}, {"fetches", fetches_}, {"failures", failures_},
                    {"paused", pausedUntil_ > o_.now()}, {"generation", gen_.load()}};
    }

    // ---- fetches ----

    // Queue a fetch (season > 0: that season, on the fast lane; season == 0: every season of the
    // series that needs it, on the background lane). Returns at once; the future says how it went.
    // Asks that need nothing resolve immediately with Ok; with no TMDB route, with Unavailable.
    std::shared_future<Outcome> ensureAsync(const std::string &tc, int s, int wantMaxEp = 0) {
        if (!canFetch() || !isTconst(tc) || s < 0) return ready(canFetch() ? Outcome::NotFound : Outcome::Unavailable);
        std::lock_guard<std::mutex> lk(mu_);
        if (stopped_) return ready(Outcome::Unavailable);
        const std::string key = tc + "|" + std::to_string(s);
        if (auto it = inflight_.find(key); it != inflight_.end()) return it->second;
        if (!needsLocked(tc, s, wantMaxEp, o_.now())) {
            auto it = cache_.find(tc);
            const bool negative = it != cache_.end() && it->is_object() && it->value("tmdbId", -1) == 0;
            return ready(negative ? Outcome::NotFound : Outcome::Ok);   // known-absent vs nothing to do
        }
        Job j;
        j.tc = tc; j.season = s; j.wantMaxEp = wantMaxEp;
        j.promise = std::make_shared<std::promise<Outcome>>();
        std::shared_future<Outcome> f = j.promise->get_future().share();
        inflight_[key] = f;
        (s > 0 ? fg_ : bg_).push_back(std::move(j));
        cv_.notify_all();   // all: a fast-lane-only worker must not swallow the wake-up of a background job
        return f;
    }

    // ensureAsync + wait up to budgetMs. Pending = still running (it completes in the background and
    // the NEXT read sees the data).
    Outcome ensure(const std::string &tc, int s, int budgetMs, int wantMaxEp = 0) {
        auto f = ensureAsync(tc, s, wantMaxEp);
        return wait(f, budgetMs);
    }
    static Outcome wait(const std::shared_future<Outcome> &f, int budgetMs) {
        if (!f.valid()) return Outcome::Unavailable;
        if (f.wait_for(std::chrono::milliseconds(std::max(0, budgetMs))) != std::future_status::ready)
            return Outcome::Pending;
        return f.get();
    }

    // Write the runtime cache now if it changed. Serialised (writeFileAtomic's temp name is fixed).
    bool flush() {
        if (o_.cachePath.empty()) return true;
        std::lock_guard<std::mutex> plk(persistMu_);
        std::string text;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!dirty_) return true;
            text = cache_.dump();
            dirty_ = false;
            lastPersist_ = o_.now();
        }
        if (!ump::writeFileAtomic(o_.cachePath, text)) {
            std::lock_guard<std::mutex> lk(mu_);
            dirty_ = true;   // try again on the next change — the in-memory data still serves
            if (o_.log)
                std::cerr << "warning: could not write " << o_.cachePath
                          << " — fetched episode metadata will be re-fetched after a restart" << std::endl;
            return false;
        }
        return true;
    }

private:
    struct Job {
        std::string tc;
        int season = 0;
        int wantMaxEp = 0;
        std::shared_ptr<std::promise<Outcome>> promise;
    };
    static constexpr int kTripAfter = 3;

    Options o_;
    const ump::Tmdb *tmdb_ = nullptr;
    // The offline seed (data/episode_map.json: ~100 series, 1.2 MB of JSON) used to live as one json DOM —
    // ~9 MB of the gateway's memory for the few series anyone opens. Now what the store reads of it: a
    // series' tmdbId and each season as its JSON text, parsed only to merge that season (the merged result is
    // remembered in seasonMemo_) — a series' DOM only for the moment it is split, the first time it is asked
    // about (perf 03.11.2026, G8; split at start it cost the gateway's start ~30 ms).
    struct SeedSeries {
        std::string text;                                        // the series as JSON text, until split…
        bool split = false;                                      // …into these two (seedLocked)
        int tmdbId = 0;                                          // what entry.value("tmdbId", 0) read
        std::unordered_map<std::string, std::string> seasons;    // "<n>" -> that season's array as JSON text
    };
    mutable std::unordered_map<std::string, SeedSeries> seed_;   // tconst -> …; no key added after construction
    std::string seedPath_;
    mutable std::mutex mu_;
    json cache_ = json::object();
    std::unordered_map<std::string, long long> backoff_;           // tconst -> retry-not-before (ms)
    std::map<std::string, std::shared_future<Outcome>> inflight_;  // "tc|season" -> the running ask
    std::deque<Job> fg_, bg_;
    std::condition_variable cv_;
    std::vector<std::thread> workers_;
    bool stopped_ = false;
    bool dirty_ = false;
    long long lastPersist_ = 0;
    int consecutiveTransient_ = 0;
    long long pausedUntil_ = 0;
    long fetches_ = 0, failures_ = 0;
    std::atomic<uint64_t> gen_{0};
    mutable std::unordered_map<std::string, json> seasonMemo_;   // seasonRefLocked: "tc|s" -> merged season
    mutable uint64_t seasonMemoGen_ = ~uint64_t(0);
    std::mutex persistMu_;

    static std::shared_future<Outcome> ready(Outcome o) {
        std::promise<Outcome> p;
        p.set_value(o);
        return p.get_future().share();
    }

    // The merged season, remembered until the store changes (perf 03.11.2026, G5): GET /api/progress asks
    // for one episode of each of its ~330 rows, and each ask merged the row's whole season out of the
    // seed and the cache again (and twice more through needs() when a relay is configured) — ~13 ms of
    // that request's CPU. Every change to cache_ bumps gen_ under mu_, which empties the memo; the seed
    // never changes after construction. Caller holds mu_; the reference lives until the next call.
    const json &seasonRefLocked(const std::string &tc, int s) const {
        const uint64_t g = gen_.load();
        if (g != seasonMemoGen_ || seasonMemo_.size() > 4096) { seasonMemo_.clear(); seasonMemoGen_ = g; }
        std::string key = tc;
        key += '|';
        key += std::to_string(s);
        auto it = seasonMemo_.find(key);
        if (it == seasonMemo_.end()) it = seasonMemo_.emplace(std::move(key), seasonLocked(tc, s)).first;
        return it->second;
    }

    // The seed's record of a series, split on first use; null when the seed has none. Caller holds mu_.
    const SeedSeries *seedLocked(const std::string &tc) const {
        auto it = seed_.find(tc);
        if (it == seed_.end()) return nullptr;
        SeedSeries &out = it->second;
        if (!out.split) {
            out.split = true;
            const json e = json::parse(out.text, nullptr, false);
            out.text = std::string();
            if (e.is_object()) {
                try { out.tmdbId = e.value("tmdbId", 0); } catch (const std::exception &) { out.tmdbId = 0; }
                if (auto ss = e.find("seasons"); ss != e.end() && ss->is_object())
                    for (const auto &[sk, arr] : ss->items())
                        if (arr.is_array()) out.seasons.emplace(sk, arr.dump());
            }
        }
        return &out;
    }
    // One season of the seed (what seed_[tc]["seasons"][sk] was), parsed; null when the seed has no such array.
    json seedSeasonLocked(const std::string &tc, const std::string &sk) const {
        const SeedSeries *ss = seedLocked(tc);
        if (!ss) return json();
        auto sit = ss->seasons.find(sk);
        if (sit == ss->seasons.end()) return json();
        return json::parse(sit->second, nullptr, false);
    }
    // The "seasons" object of one series' entry (seed or cache), or null.
    static const json *seasonsIn(const json *entry) {
        if (!entry || !entry->is_object()) return nullptr;
        auto s = entry->find("seasons");
        return (s != entry->end() && s->is_object()) ? &*s : nullptr;
    }

    static json mergeSeasons(const json *older, const json *newer) {
        std::map<int, json> merged;
        for (const json *season : {older, newer}) {
            if (!season || !season->is_array()) continue;
            for (const auto &ep : *season) {
                if (!ep.is_object() || !ep.contains("n") || !ep["n"].is_number_integer()) continue;
                const int n = ep["n"].get<int>();
                auto &row = merged[n];
                if (row.is_null()) row = {{"n", n}, {"name", ""}, {"still", ""}, {"overview", ""}};
                for (const char *key : {"name", "fallbackName"}) {
                    auto value = ep.find(key);
                    if (value != ep.end() && value->is_string()
                        && !ump::Tmdb::isPlaceholderEpisodeName(value->get_ref<const std::string &>()))
                        row[key] = *value;
                }
                for (const char *key : {"still", "overview"}) {
                    auto value = ep.find(key);
                    if (value != ep.end() && value->is_string() && !value->get_ref<const std::string &>().empty())
                        row[key] = *value;
                }
            }
        }
        json arr = json::array();
        for (auto &[n, row] : merged) arr.push_back(std::move(row));
        return arr;
    }

    json seasonLocked(const std::string &tc, int s) const {
        const std::string sk = std::to_string(s);
        const json seedSeason = seedSeasonLocked(tc, sk);
        const json *cached = nullptr;
        const auto ce = cache_.find(tc);
        if (const json *ss = seasonsIn(ce != cache_.end() ? &*ce : nullptr))
            if (auto it = ss->find(sk); it != ss->end()) cached = &*it;
        json rows = mergeSeasons(&seedSeason, cached);
        for (auto &row : rows) {
            if (!row.contains("fallbackName")) continue;
            if (row["name"] == "") row["name"] = row["fallbackName"];
            else row.erase("fallbackName");
        }
        return rows;
    }

    int tmdbIdLocked(const std::string &tc) const {
        if (const auto ce = cache_.find(tc); ce != cache_.end() && ce->is_object()) {
            const int id = ce->value("tmdbId", 0);
            if (id > 0) return id;
        }
        if (const SeedSeries *ss = seedLocked(tc); ss && ss->tmdbId > 0) return ss->tmdbId;
        return 0;
    }

    long long staleForLocked(const std::string &tc) const {
        auto it = cache_.find(tc);
        const std::string st = (it != cache_.end() && it->is_object()) ? it->value("status", std::string()) : std::string();
        return (st == "Ended" || st == "Canceled") ? o_.endedStaleMs : o_.staleMs;
    }

    static bool hasHoles(const json &arr, int wantMaxEp) {
        int maxN = 0;
        for (const auto &ep : arr) {
            if (ep["name"] == "" || ep.contains("fallbackName") || ep["still"] == "") return true;
            maxN = std::max(maxN, ep.value("n", 0));
        }
        return wantMaxEp > maxN;
    }

    bool seasonNeedsLocked(const std::string &tc, int s, int wantMaxEp, long long now) const {
        const json *entry = nullptr;
        if (auto it = cache_.find(tc); it != cache_.end() && it->is_object()) entry = &*it;
        const std::string sk = std::to_string(s);
        if (entry) {
            auto fe = entry->find("fetched");
            if (fe != entry->end() && fe->is_object() && fe->contains(sk) && (*fe)[sk].is_number_integer()) {
                // An EMPTY fetched season (TMDB listed no episodes for it yet — an announced season)
                // is not "complete": hasHoles() of [] is false, so without this it was never asked
                // about again unless a title page happened to pass its episode count.
                const json &merged = seasonRefLocked(tc, s);
                if (!merged.empty() && !hasHoles(merged, wantMaxEp)) return false;
                const auto fallback = entry->find("fallbackChecked");
                if ((fallback == entry->end() || !fallback->contains(sk)) && needsFallbackNamesLocked(merged))
                    return true;   // upgrade a cache written before the English fallback was available
                return now - (*fe)[sk].get<long long>() > staleForLocked(tc);
            }
            // TMDB (recently) listed fewer seasons than this — do not ask about a season it lacks.
            const int ns = entry->value("numSeasons", 0);
            const long long ca = entry->value("checkedAt", 0LL);
            if (ns > 0 && s > ns && now - ca <= staleForLocked(tc)) return false;
        }
        const json &merged = seasonRefLocked(tc, s);
        if (!merged.empty()) return hasHoles(merged, wantMaxEp);   // seed-only: fetch once to fill holes
        return true;
    }

    bool needsLocked(const std::string &tc, int s, int wantMaxEp, long long now) const {
        if (!canFetch() || !isTconst(tc)) return false;
        if (auto b = backoff_.find(tc); b != backoff_.end() && b->second > now) return false;
        auto it = cache_.find(tc);
        if (it != cache_.end() && it->is_object() && it->value("tmdbId", -1) == 0
            && now - it->value("checkedAt", 0LL) < o_.negativeTtlMs)
            return false;                                       // TMDB has no such series (recently)
        if (s > 0) return seasonNeedsLocked(tc, s, wantMaxEp, now);
        // Whole series: known header still fresh → only the seasons that themselves need it.
        if (it != cache_.end() && it->is_object() && it->value("numSeasons", 0) > 0
            && now - it->value("checkedAt", 0LL) <= staleForLocked(tc)) {
            const int ns = it->value("numSeasons", 0);
            for (int k = 1; k <= ns; ++k)
                if (seasonNeedsLocked(tc, k, 0, now)) return true;
            return false;
        }
        return true;
    }

    json &entryLocked(const std::string &tc) {
        json &e = cache_[tc];
        if (!e.is_object()) e = json::object();
        return e;
    }

    void storeSeasonLocked(const std::string &tc, int tmdbId, int s,
                           const std::vector<ump::Tmdb::EpisodeInfo> &eps, long long now) {
        json &e = entryLocked(tc);
        e["tmdbId"] = tmdbId;   // the cache stays self-sufficient even for a series the seed knew
        json arr = json::array();
        for (const auto &ep : eps) arr.push_back(json{{"n", ep.n}, {"name", ep.name}, {"still", ep.still}, {"overview",ep.overview}});
        const std::string sk = std::to_string(s);
        if (!e.contains("seasons") || !e["seasons"].is_object()) e["seasons"] = json::object();
        if (!e.contains("fetched") || !e["fetched"].is_object()) e["fetched"] = json::object();
        // A partial response may omit whole episodes as well as individual names or images.
        auto &saved = e["seasons"][sk];
        saved = mergeSeasons(&saved, &arr);
        e["fetched"][sk] = now;
        dirty_ = true;
        ++gen_;
    }

    bool needsFallbackNamesLocked(const json &rows) const {
        if (o_.language == "en-US") return false;
        return std::any_of(rows.begin(), rows.end(), [](const json &row) { return row["name"] == ""; });
    }

    void fillFallbackNames(const std::string &tc, int tmdbId, const std::vector<int> &seasons) {
        if (seasons.empty()) return;
        std::vector<ump::Tmdb::SeasonMeta> translated;
        if (seasons.size() == 1) {
            auto result = tmdb_->seasonMeta(tmdbId, seasons.front(), "en-US");
            if (!result) { noteTransient(tc, "English season names"); return; }
            translated.push_back(std::move(*result));
        } else {
            auto result = tmdb_->seriesMeta(tmdbId, seasons, "en-US");
            if (!result) { noteTransient(tc, "English season names"); return; }
            translated = std::move(result->seasons);
        }
        noteSuccess();
        std::lock_guard<std::mutex> lk(mu_);
        auto &entry = entryLocked(tc);
        for (int s : seasons) {
            const auto key = std::to_string(s);
            auto &saved = entry["seasons"][key];
            json names = json::array();
            for (const auto &season : translated) {
                if (season.season != s) continue;
                for (const auto &ep : season.episodes)
                    if (!ep.name.empty()) names.push_back({{"n", ep.n}, {"fallbackName", ep.name}});
                break;
            }
            saved = mergeSeasons(&saved, &names);
            entry["fallbackChecked"][key] = true;
        }
        dirty_ = true;
        ++gen_;
    }

    // A transient failure: never persisted; back off this tconst, and pause everything once the
    // failures run in a row (the relay/VPS is down — do not pay a timeout per request meanwhile).
    void noteTransient(const std::string &tc, const char *what) {
        std::lock_guard<std::mutex> lk(mu_);
        const long long now = o_.now();
        backoff_[tc] = now + o_.backoffMs;
        ++failures_;
        if (++consecutiveTransient_ >= kTripAfter && pausedUntil_ <= now) {
            pausedUntil_ = now + o_.pauseMs;
            if (o_.log)
                std::cout << "Episode meta: " << consecutiveTransient_ << " TMDB failures in a row (last: "
                          << tc << " " << what << ") - pausing fetches for " << o_.pauseMs / 1000 << " s" << std::endl;
        }
    }
    void noteSuccess() {
        std::lock_guard<std::mutex> lk(mu_);
        consecutiveTransient_ = 0;
        ++fetches_;
    }

    Outcome run(const Job &j) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            const long long now = o_.now();
            // Re-check: the ask may have been satisfied meanwhile (another lane, the whole-series job).
            if (!needsLocked(j.tc, j.season, j.wantMaxEp, now)) {
                auto it = cache_.find(j.tc);
                return (it != cache_.end() && it->is_object() && it->value("tmdbId", -1) == 0)
                           ? Outcome::NotFound : Outcome::Ok;
            }
            if (pausedUntil_ > now) return Outcome::Transient;
        }
        int id = tmdbIdOf(j.tc);
        if (id <= 0) {
            auto r = tmdb_->tvIdByImdb(j.tc);
            if (!r) { noteTransient(j.tc, "find"); return Outcome::Transient; }
            noteSuccess();
            std::lock_guard<std::mutex> lk(mu_);
            json &e = entryLocked(j.tc);
            e["tmdbId"] = *r;
            e["checkedAt"] = o_.now();   // for a negative: when TMDB said so
            dirty_ = true;
            ++gen_;
            if (*r <= 0) {
                if (o_.log) std::cout << "Episode meta: " << j.tc << " - TMDB has no series for it" << std::endl;
                return Outcome::NotFound;
            }
            id = *r;
            e.erase("checkedAt");        // positive ids carry the HEADER time here, not the lookup's
        }
        if (j.season > 0) {
            auto r = tmdb_->seasonMeta(id, j.season, o_.language);
            if (!r) { noteTransient(j.tc, "season"); return Outcome::Transient; }
            noteSuccess();
            bool needsFallback;
            {
                std::lock_guard<std::mutex> lk(mu_);
                storeSeasonLocked(j.tc, id, j.season, r->episodes, o_.now());
                needsFallback = needsFallbackNamesLocked(seasonRefLocked(j.tc, j.season));
            }
            if (needsFallback) fillFallbackNames(j.tc, id, {j.season});
            if (o_.log) {
                std::lock_guard<std::mutex> lk(mu_);
                logSeasonLocked(j.tc, j.season);
            }
            return Outcome::Ok;
        }
        // Whole series: the header first (status + season count), then only the seasons that need
        // it, ≤20 per request via append_to_response — halving a chunk on a transient failure, the
        // way tools/build_episode_map.py learned to (a fat append of 8 × 23-episode seasons came back
        // 504 from the mirror while 4 went through in under a second).
        auto hdr = tmdb_->seriesMeta(id, {}, o_.language);
        if (!hdr) { noteTransient(j.tc, "series"); return Outcome::Transient; }
        noteSuccess();
        std::vector<int> todo;
        {
            std::lock_guard<std::mutex> lk(mu_);
            json &e = entryLocked(j.tc);
            const long long now = o_.now();
            if (hdr->tmdbId <= 0) {          // the id vanished on TMDB (merged/deleted): forget it
                e["tmdbId"] = 0;
                e["checkedAt"] = now;
                dirty_ = true; ++gen_;
                return Outcome::NotFound;
            }
            e["tmdbId"] = id;
            e["status"] = hdr->status;
            e["numSeasons"] = hdr->numberOfSeasons;
            e["checkedAt"] = now;
            dirty_ = true; ++gen_;
            for (int k = 1; k <= hdr->numberOfSeasons; ++k)
                if (seasonNeedsLocked(j.tc, k, 0, now)) todo.push_back(k);
        }
        std::deque<std::vector<int>> pending;
        for (size_t i = 0; i < todo.size(); i += 20)
            pending.emplace_back(todo.begin() + static_cast<long>(i), todo.begin() + static_cast<long>(std::min(todo.size(), i + 20)));
        int stored = 0;
        while (!pending.empty()) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (stopped_) break;
            }
            std::vector<int> chunk = std::move(pending.front());
            pending.pop_front();
            auto r = tmdb_->seriesMeta(id, chunk, o_.language);
            if (!r) {
                if (chunk.size() > 1) {
                    const size_t mid = chunk.size() / 2;
                    pending.emplace_front(chunk.begin() + static_cast<long>(mid), chunk.end());
                    pending.emplace_front(chunk.begin(), chunk.begin() + static_cast<long>(mid));
                    continue;
                }
                noteTransient(j.tc, "seasons");
                return stored ? Outcome::Ok : Outcome::Transient;   // what did arrive is kept
            }
            noteSuccess();
            std::vector<int> needsFallback;
            {
                std::lock_guard<std::mutex> lk(mu_);
                const long long now = o_.now();
                for (int k : chunk) {
                    std::vector<ump::Tmdb::EpisodeInfo> eps;
                    for (const auto &sm : r->seasons) if (sm.season == k) { eps = sm.episodes; break; }
                    storeSeasonLocked(j.tc, id, k, eps, now);   // absent = TMDB has no such season: stored empty
                    if (needsFallbackNamesLocked(seasonRefLocked(j.tc, k))) needsFallback.push_back(k);
                    ++stored;
                }
            }
            fillFallbackNames(j.tc, id, needsFallback);
        }
        if (o_.log && stored) {
            std::lock_guard<std::mutex> lk(mu_);
            std::cout << "Episode meta: " << j.tc << " - " << stored << " season(s) fetched ("
                      << hdr->status << ", " << hdr->numberOfSeasons << " on TMDB)" << std::endl;
        }
        return Outcome::Ok;
    }

    void logSeasonLocked(const std::string &tc, int s) const {
        int n = 0, named = 0, stills = 0;
        for (const auto &ep : seasonLocked(tc, s)) {
            ++n;
            if (!ep.value("name", std::string()).empty()) ++named;
            if (!ep.value("still", std::string()).empty()) ++stills;
        }
        std::cout << "Episode meta: " << tc << " s" << s << " - " << n << " episodes, " << named
                  << " named, " << stills << " with a still" << std::endl;
    }

    void workerLoop(bool fgOnly) {
        for (;;) {
            Job j;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [&] { return stopped_ || !fg_.empty() || (!fgOnly && !bg_.empty()); });
                if (stopped_) return;
                std::deque<Job> &q = !fg_.empty() ? fg_ : bg_;   // the season a user is looking at first
                j = std::move(q.front());
                q.pop_front();
            }
            Outcome out = Outcome::Transient;
            try { out = run(j); }
            catch (const std::exception &ex) {
                if (o_.log) std::cerr << "warning: episode meta fetch for " << j.tc << " threw: " << ex.what() << std::endl;
            } catch (...) {}
            bool persistNow = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                inflight_.erase(j.tc + "|" + std::to_string(j.season));
                persistNow = dirty_ && ((fg_.empty() && bg_.empty()) || o_.now() - lastPersist_ >= o_.persistEveryMs);
            }
            j.promise->set_value(out);
            if (persistNow) flush();
        }
    }
};

// ---- TMDB image hosts (S5) --------------------------------------------------------------------

// Which URLs may serve a TMDB image, best first. `u` is the CANONICAL url — what the catalog/episode
// data carries and what /api/img caches under (fnv(u)), so the 970 covers cached before this existed
// stay valid and the relay's token never reaches a file name or a client. Only the FETCH moves:
//   1. the relay's image route  <relay>/img/t/p/<size>/<file>  (cached on the VPS for 30 days);
//   2. http://image.tmdb.org/t/p/…   (TMDB's CDN answers plain HTTP — verified 200 on 2026-09-23);
//   3. http://imagetmdb.com/t/p/…    (the mirror every still in data/episode_map.json points at).
// Both image.tmdb.org and imagetmdb.com URLs get all three, since they are the same files. Anything
// else keeps the old rule: this client has no TLS, so https is fetched as http.
struct ImageLeg { std::string url; bool relay = false; };

// `rest` ("<size>/<file>", after /t/p/) looks exactly like a TMDB image and nothing else: a short
// lowercase size, then ONE file name of [A-Za-z0-9_-] with an image extension. Why so strict: the relay
// leg is <relay>/img/t/p/<rest>, and a rest like "w300/../../../tmdb/3/tv/1399?append_to_response=…"
// climbs out of the relay's image route into its API route — any LAN client could then spend the
// relay's key and its per-IP rate budget (shared with the episode store, whose 503s would trip its
// pause) through /api/img (review 2026-09-23). So no '.' outside the extension, no '?', '#', '%'.
// `relayOk` narrows further to the sizes this system renders (posters w500, backdrops w780, stills
// w300, cast w185, plus TMDB's smaller standard ones): an odd or "original" size is still fetched
// from TMDB's public hosts, it just does not fill the VPS cache.
inline bool isTmdbImageRest(const std::string &rest, bool *relayOk = nullptr) {
    if (relayOk) *relayOk = false;
    const size_t slash = rest.find('/');
    if (slash == std::string::npos || slash == 0 || slash > 16) return false;
    for (size_t i = 0; i < slash; ++i) {
        const char c = rest[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    const std::string file = rest.substr(slash + 1);
    const size_t dot = file.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot > 64) return false;
    for (size_t i = 0; i < dot; ++i) {
        const char c = file[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    const std::string ext = file.substr(dot + 1);
    if (ext != "jpg" && ext != "jpeg" && ext != "png" && ext != "webp" && ext != "svg") return false;
    if (relayOk) {
        const std::string size = rest.substr(0, slash);
        for (const char *s : {"w92", "w154", "w185", "w300", "w342", "w500", "w780"})
            if (size == s) { *relayOk = true; break; }
    }
    return true;
}

inline std::vector<ImageLeg> imageFetchLegs(const std::string &u, const std::string &relayBase) {
    std::vector<ImageLeg> legs;
    const size_t schemeEnd = u.find("://");
    if (schemeEnd == std::string::npos) return legs;
    const size_t hostBeg = schemeEnd + 3;
    const size_t pathBeg = u.find('/', hostBeg);
    std::string host = u.substr(hostBeg, pathBeg == std::string::npos ? std::string::npos : pathBeg - hostBeg);
    for (auto &c : host) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (const auto col = host.find(':'); col != std::string::npos) host.resize(col);
    const std::string path = pathBeg == std::string::npos ? std::string("/") : u.substr(pathBeg);
    const bool tmdbHost = host == "image.tmdb.org" || host == "imagetmdb.com" || host == "www.imagetmdb.com";
    if (tmdbHost && path.rfind("/t/p/", 0) == 0 && path.size() > 5) {
        const std::string rest = path.substr(5);   // "<size>/<file>"
        bool relayOk = false;
        if (!isTmdbImageRest(rest, &relayOk)) return {};   // not an image: no leg at all (-> 404)
        if (!relayBase.empty() && relayOk) {
            std::string rb = relayBase;
            while (!rb.empty() && rb.back() == '/') rb.pop_back();
            legs.push_back({rb + "/img/t/p/" + rest, true});
        }
        legs.push_back({"http://image.tmdb.org/t/p/" + rest, false});
        legs.push_back({"http://imagetmdb.com/t/p/" + rest, false});
        return legs;
    }
    if (u.rfind("https://", 0) == 0) legs.push_back({"http://" + u.substr(8), false});
    else legs.push_back({u, false});
    return legs;
}

} // namespace umpgw
