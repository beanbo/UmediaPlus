#pragma once
// HYBRID RECOMMENDATION ENGINE (server/Recommendations.h).
//
// Pure, Qt-free, unit-testable recommendation & similarity core powering:
//   * GET /api/recommendations   — «Для вас» (taste-profile shelf) + up to 3 diverse «Потому что вы смотрели X»
//   * GET /api/catalog & /rows   — balanced taste-aware HomeFeed + dynamic injection of playable series_index cards
//   * GET /api/similar           — multi-signal item-to-item similarity (normalized RU/EN genres, IDF, TMDB graph)
//
// Signals fused (gracefully degrades to local signals when TMDB cache is empty or relay is off):
//   1. TMDB collaborative-filtering graph (forward + reverse recommendations, similar, 2nd-order neighborhood)
//   2. True franchise identity (TMDB belongs_to_collection + normalized title collectionKey)
//   3. IDF-weighted cosine similarity on unified RU/EN/TMDB genres (breaks the old EN vs RU island bug)
//   4. IDF-weighted cosine similarity on TMDB semantic keywords
//   5. Creative talent overlap (directors, TV showrunners/creators, top-billed cast)
//   6. Era proximity, media type match, cultural/language match, Bayesian IMDb quality prior
//   7. Full viewer engagement model: aggregated per-title ProgressStore + ProgressFinished + WatchSessions +
//      off-catalog seed recovery (series_index, CDN path hints, IMDb index) + Watchlist (+0.55) +
//      explicit «Не предлагать» dismissals (-0.85, hard-excluded) + stale early abandonment (-0.30)
//   8. Diversity re-ranking (MMR + per-franchise cap + movie/series balance + cross-shelf deduplication +
//      daily seeded rotation so shelves stay stable tonight and refresh tomorrow).
#include "CatalogOps.h"
#include "HomeFeed.h"
#include "RecMetaStore.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace umpgw {

// Extract numeric cat_id from a umedia URL ("...cat_id=6062&..." -> "6062"), empty if none.
inline std::string recCatIdKey(const std::string &s) {
    const size_t p = s.find("cat_id=");
    if (p == std::string::npos) return {};
    size_t i = p + 7, e = i;
    while (e < s.size() && std::isdigit(static_cast<unsigned char>(s[e]))) ++e;
    return e > i ? s.substr(i, e - i) : std::string();
}

// Percent-decode a URL path segment ("%D0%AF" -> "Я"). Invalid escapes pass through verbatim.
inline std::string recUrlDecode(const std::string &s) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += static_cast<char>((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

// Recover movie title, year and genre folder from a direct Umedia CDN file URL in watch history, e.g.:
//   http://cdn6.umedia.click/MediaK/%D0%92%D0%B8%D0%B4%D0%B5%D0%BE/%D0%A4%D0%B0%D0%BD%D1%82%D0%B0%D1%81%D1%82%D0%B8%D0%BA%D0%B0/%D0%AF%2C%20%D1%80%D0%BE%D0%B1%D0%BE%D1%82%202004%20HD%20720p%20FD.mkv
// -> {title: "Я, робот", year: 2004, genre: "Фантастика"}.
struct CdnFilmHint {
    std::string title;
    int year = 0;
    std::string genre;   // canonical RU genre label if recognized from parent folder
    bool valid() const { return !title.empty(); }
};

inline CdnFilmHint parseCdnFilmHint(const std::string &url) {
    CdnFilmHint h;
    if (url.find("http://") != 0 && url.find("https://") != 0) return h;
    const size_t q = url.find('?');
    const std::string pathOnly = (q == std::string::npos) ? url : url.substr(0, q);
    const size_t lastSlash = pathOnly.rfind('/');
    if (lastSlash == std::string::npos || lastSlash + 1 >= pathOnly.size()) return h;
    std::string file = recUrlDecode(pathOnly.substr(lastSlash + 1));
    // Must look like a video file (not search.php / serials.php).
    const size_t dot = file.rfind('.');
    if (dot == std::string::npos || dot == 0) return h;
    std::string ext = file.substr(dot);
    for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext != ".mkv" && ext != ".mp4" && ext != ".avi" && ext != ".mov" && ext != ".m4v" && ext != ".ts")
        return h;
    file.resize(dot);

    // Parent directory often names the genre ("Фантастика", "Анимация", "Драмы", "Комедии").
    const size_t prevSlash = pathOnly.rfind('/', lastSlash - 1);
    if (prevSlash != std::string::npos && prevSlash + 1 < lastSlash) {
        static const std::set<std::string> kKnownGenres = {
            "Драма", "Приключения", "Боевик", "Криминал", "Комедия", "Триллер", "Мультфильм",
            "Аниме", "Фэнтези", "Фантастика", "Ужасы", "Детектив", "Мелодрама", "Семейный",
            "Биография", "История", "Военный", "Документальный", "Мюзикл", "Музыка", "Вестерн",
            "Спорт", "Реальное ТВ"
        };
        const std::string folder = recUrlDecode(pathOnly.substr(prevSlash + 1, lastSlash - prevSlash - 1));
        const std::string mapped = genreLabel(folder);
        if (kKnownGenres.count(mapped) > 0) h.genre = mapped;
    }

    // Find the last plausible 4-digit release year (1920..2035) bounded by non-digits.
    size_t yearPos = std::string::npos;
    int yearVal = 0;
    for (size_t i = 0; i + 4 <= file.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(file[i])) ||
            !std::isdigit(static_cast<unsigned char>(file[i + 1])) ||
            !std::isdigit(static_cast<unsigned char>(file[i + 2])) ||
            !std::isdigit(static_cast<unsigned char>(file[i + 3]))) continue;
        if (i > 0 && std::isdigit(static_cast<unsigned char>(file[i - 1]))) continue;
        if (i + 4 < file.size() && std::isdigit(static_cast<unsigned char>(file[i + 4]))) continue;
        const int y = std::stoi(file.substr(i, 4));
        if (y >= 1920 && y <= 2035) { yearPos = i; yearVal = y; }
    }
    std::string rawTitle = (yearPos != std::string::npos && yearPos > 0) ? file.substr(0, yearPos) : file;
    h.year = yearVal;

    // Strip trailing parenthetical tags like "(HDR)", "(4K)", "(1080p)", "[...]" and whitespace/separators.
    auto trimTrail = [](std::string &s) {
        while (!s.empty()) {
            const char b = s.back();
            if (b == ' ' || b == '\t' || b == '.' || b == '_' || b == '-' || b == '(' || b == '[') s.pop_back();
            else break;
        }
        size_t a = 0;
        while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '_')) ++a;
        if (a > 0) s.erase(0, a);
    };
    for (int pass = 0; pass < 3; ++pass) {
        trimTrail(rawTitle);
        if (!rawTitle.empty() && rawTitle.back() == ')') {
            const size_t open = rawTitle.rfind('(');
            if (open != std::string::npos && open > 0) { rawTitle.resize(open); continue; }
        }
        if (!rawTitle.empty() && rawTitle.back() == ']') {
            const size_t open = rawTitle.rfind('[');
            if (open != std::string::npos && open > 0) { rawTitle.resize(open); continue; }
        }
        break;
    }
    trimTrail(rawTitle);
    h.title = rawTitle;
    return h;
}

// Infer a rough ISO-639-1 language tag from a Russian country label when TMDB language is not cached yet.
inline std::string inferLangFromCountry(const std::string &country) {
    if (country.empty()) return {};
    const std::string low = foldGenreLower(country);
    if (low.find("россия") != std::string::npos || low.find("ссср") != std::string::npos) return "ru";
    if (low.find("сша") != std::string::npos || low.find("великобритания") != std::string::npos ||
        low.find("канада") != std::string::npos || low.find("австралия") != std::string::npos) return "en";
    if (low.find("япония") != std::string::npos) return "ja";
    if (low.find("корея") != std::string::npos) return "ko";
    if (low.find("франция") != std::string::npos) return "fr";
    if (low.find("германия") != std::string::npos) return "de";
    if (low.find("испания") != std::string::npos) return "es";
    if (low.find("италия") != std::string::npos) return "it";
    if (low.find("турция") != std::string::npos) return "tr";
    return {};
}

// Unified representation of a candidate or watched seed across catalog, series_index, history & TMDB.
struct RecItem {
    std::string id;
    std::string title;
    std::string origTitle;
    std::string type;                  // "movie" | "series"
    std::string tconst;                // "tt..."
    std::string catKey;                // numeric umedia cat_id
    std::string collKey;               // normalized franchise key
    std::string origCollKey;           // franchise key from origTitle (matches Russian & English sequels)
    std::string poster;
    std::string country;
    std::string lang;                  // ISO-639-1 ("en", "ru", "ja"...)
    double imdb = 0.0;
    double votes = 0.0;
    int year = 0;
    bool available = true;
    bool fromSeriesIndex = false;
    std::vector<std::string> genres;   // unique canonical RU labels

    // TMDB enrichment (populated from RecFeatureSnapshot when cached)
    int tmdbId = 0;
    bool tmdbTv = false;
    int collectionId = 0;
    std::vector<int> keywords;
    std::vector<int> directors;
    std::vector<int> cast;
    std::vector<int> tmdbRecs;
    std::vector<int> tmdbSim;

    int64_t tmdbKey() const { return tmdbMediaKey(tmdbTv, tmdbId); }
};

inline void addUniqueGenre(std::vector<std::string> &dst, const std::string &raw) {
    for (const auto &l : genreLabels(raw)) {
        if (l.empty()) continue;
        if (std::find(dst.begin(), dst.end(), l) == dst.end()) dst.push_back(l);
    }
}

inline void finalizeItemKeys(RecItem &it) {
    if (it.tconst.empty() && it.id.rfind("imdb_tt", 0) == 0) it.tconst = it.id.substr(5);
    if (it.catKey.empty()) it.catKey = recCatIdKey(it.id);
    if (it.collKey.empty() && !it.title.empty()) it.collKey = ump::collectionKey(it.title);
    if (it.origCollKey.empty() && !it.origTitle.empty()) it.origCollKey = ump::collectionKey(it.origTitle);
    if (it.lang.empty() && !it.country.empty()) it.lang = inferLangFromCountry(it.country);
}

inline void applyTmdbFeatures(RecItem &it, const RecFeatureSnapshot *meta) {
    if (!meta || it.tconst.empty()) return;
    const RecFeatureEntry *e = meta->find(it.tconst);
    if (!e || !e->valid()) return;
    it.tmdbId = e->tmdbId;
    it.tmdbTv = e->tv;
    it.collectionId = e->collectionId;
    if (!e->lang.empty()) it.lang = e->lang;
    for (const auto &g : e->genres) addUniqueGenre(it.genres, g);
    it.keywords = e->keywords;
    it.directors = e->directors;
    it.cast = e->cast;
    it.tmdbRecs = e->recommendations;
    it.tmdbSim = e->similar;
}

inline RecItem recItemFromCatalogJson(const std::string &id, const nlohmann::json &t,
                                      const RecFeatureSnapshot *meta = nullptr) {
    RecItem it;
    it.id = id;
    it.title = t.value("title", std::string());
    it.origTitle = t.value("origTitle", std::string());
    it.type = t.value("type", std::string());
    it.tconst = t.value("imdbId", std::string());
    it.poster = t.value("poster", std::string());
    it.imdb = t.value("imdb", 0.0);
    it.votes = t.value("imdbVotes", 0.0);
    it.year = t.value("year", 0);
    it.available = t.value("available", false);
    if (t.contains("genres") && t["genres"].is_array())
        for (const auto &g : t["genres"]) if (g.is_string()) addUniqueGenre(it.genres, g.get<std::string>());
    finalizeItemKeys(it);
    applyTmdbFeatures(it, meta);
    return it;
}

// Project a playable series_index RecItem into the exact catalog card JSON shape expected by Qt/TV clients.
inline nlohmann::json recSeriesCardJson(const RecItem &it, int age = -1) {
    static const char *kPal[][2] = {
        {"#264d3a", "#0c1a13"}, {"#4d2630", "#1a0c10"}, {"#26404d", "#0c151a"}, {"#4d3b26", "#1a140c"},
        {"#33264d", "#110c1a"}, {"#264d47", "#0c1a18"}, {"#4d2642", "#1a0c16"}, {"#3d4d26", "#141a0c"},
    };
    const uint64_t h = fnv1a(it.id);
    const size_t pi = static_cast<size_t>(h % 8);
    std::string desc;
    if (!it.country.empty()) desc = it.country;
    if (!it.genres.empty()) {
        if (!desc.empty()) desc += " · ";
        for (size_t i = 0; i < it.genres.size(); ++i) {
            if (i) desc += ", ";
            desc += it.genres[i];
        }
    }
    if (desc.empty()) desc = "Сериал из каталога Umedia.";
    nlohmann::json t{
        {"id", it.id},
        {"title", it.title},
        {"type", "series"},
        {"mediaKind", "series"},
        {"source", "umedia"},
        {"dub", "umedia"},
        {"available", true},
        {"seasons", 1},
        {"year", it.year},
        {"imdb", it.imdb},
        {"imdbVotes", it.votes},
        {"tmdb", 0.0},
        {"genres", it.genres},
        {"poster", it.poster},
        {"desc", desc},
        {"quality", ""},
        {"runtime", ""},
        {"age", age >= 0 ? (std::to_string(age) + "+") : std::string()},
        {"g0", kPal[pi][0]},
        {"g1", kPal[pi][1]},
        {"ga", static_cast<int>((h >> 3) % 360)},
    };
    if (!it.origTitle.empty()) t["origTitle"] = it.origTitle;
    if (!it.tconst.empty()) t["imdbId"] = it.tconst;
    return t;
}

inline double recBayesImdb(double imdb, double votes) {
    if (imdb <= 0.0) return 6.2;
    if (votes <= 0.0) return imdb;
    constexpr double kC = 6.8, kM = 5000.0;
    return (votes * imdb + kM * kC) / (votes + kM);
}

inline bool sameFranchise(const RecItem &a, const RecItem &b) {
    if (a.collectionId > 0 && a.collectionId == b.collectionId) return true;
    if (!a.collKey.empty() && !b.collKey.empty() && a.collKey == b.collKey) return true;
    if (!a.origCollKey.empty() && !b.origCollKey.empty() && a.origCollKey == b.origCollKey) return true;
    return false;
}

inline std::string franchiseBucketKey(const RecItem &it) {
    if (it.collectionId > 0) return "c:" + std::to_string(it.collectionId);
    if (!it.origCollKey.empty()) return "o:" + it.origCollKey;
    if (!it.collKey.empty()) return "t:" + it.collKey;
    return {};
}

// Indexed candidate universe with corpus IDF weights and O(1) lookup maps.
struct RecCorpus {
    std::vector<RecItem> items;
    std::unordered_map<std::string, size_t> byId;
    std::unordered_map<std::string, size_t> byTconst;
    std::unordered_map<std::string, size_t> byCatKey;
    std::unordered_map<int64_t, size_t> byTmdbKey;
    std::unordered_map<std::string, double> genreIdf;
    std::unordered_map<int, double> kwIdf;
    std::vector<double> genreNorm;
    std::vector<double> kwNorm;
    double defaultGenreIdf = 1.5;
    double defaultKwIdf = 2.0;

    double idfGenre(const std::string &g) const {
        auto it = genreIdf.find(g);
        return it == genreIdf.end() ? defaultGenreIdf : it->second;
    }
    double idfKw(int k) const {
        auto it = kwIdf.find(k);
        return it == kwIdf.end() ? defaultKwIdf : it->second;
    }

    static RecCorpus build(const nlohmann::json &catalogTitles,
                           const std::vector<RecItem> &seriesPool,
                           const RecFeatureSnapshot *meta,
                           bool playableOnly = true) {
        RecCorpus c;
        if (catalogTitles.is_object()) {
            // Deterministic sorted order by id.
            std::vector<std::string> ids;
            ids.reserve(catalogTitles.size());
            for (const auto &[id, t] : catalogTitles.items()) {
                if (!t.is_object()) continue;
                if (playableOnly && !t.value("available", false)) continue;
                if (isAudioSource(t.value("source", std::string()))) continue;
                ids.push_back(id);
            }
            std::sort(ids.begin(), ids.end());
            for (const auto &id : ids) {
                RecItem it = recItemFromCatalogJson(id, catalogTitles.at(id), meta);
                c.addItem(std::move(it));
            }
        }
        // Add playable series_index candidates that do not collide with any catalog title.
        for (RecItem it : seriesPool) {
            it.fromSeriesIndex = true;
            it.available = true;
            if (it.type.empty()) it.type = "series";
            finalizeItemKeys(it);
            if (c.byId.count(it.id)) continue;
            if (!it.tconst.empty() && c.byTconst.count(it.tconst)) continue;
            if (!it.catKey.empty() && c.byCatKey.count(it.catKey)) continue;
            applyTmdbFeatures(it, meta);
            c.addItem(std::move(it));
        }
        c.computeIdf();
        return c;
    }

private:
    void addItem(RecItem &&it) {
        const size_t idx = items.size();
        byId.emplace(it.id, idx);
        if (!it.tconst.empty()) byTconst.try_emplace(it.tconst, idx);
        if (!it.catKey.empty()) byCatKey.try_emplace(it.catKey, idx);
        if (const int64_t tk = it.tmdbKey(); tk != 0) byTmdbKey.try_emplace(tk, idx);
        items.push_back(std::move(it));
    }
    void computeIdf() {
        const double n = static_cast<double>(std::max<size_t>(1, items.size()));
        std::unordered_map<std::string, size_t> gDf;
        std::unordered_map<int, size_t> kwDf;
        size_t nKwDocs = 0;
        for (const auto &it : items) {
            for (const auto &g : it.genres) ++gDf[g];
            if (!it.keywords.empty()) {
                ++nKwDocs;
                for (int kw : it.keywords) ++kwDf[kw];
            }
        }
        defaultGenreIdf = std::log((n + 1.0) / 2.0) + 0.5;
        for (const auto &[g, df] : gDf)
            genreIdf[g] = std::log((n + 1.0) / (static_cast<double>(df) + 1.0)) + 0.5;
        const double nk = static_cast<double>(std::max<size_t>(1, nKwDocs));
        defaultKwIdf = std::log((nk + 1.0) / 2.0) + 0.5;
        for (const auto &[kw, df] : kwDf)
            kwIdf[kw] = std::log((nk + 1.0) / (static_cast<double>(df) + 1.0)) + 0.5;

        genreNorm.resize(items.size(), 0.0);
        kwNorm.resize(items.size(), 0.0);
        for (size_t i = 0; i < items.size(); ++i) {
            double gs = 0.0;
            for (const auto &g : items[i].genres) { const double w = idfGenre(g); gs += w * w; }
            genreNorm[i] = std::sqrt(gs);
            double ks = 0.0;
            for (int kw : items[i].keywords) { const double w = idfKw(kw); ks += w * w; }
            kwNorm[i] = std::sqrt(ks);
        }
    }
};

namespace rec_detail {

inline int indexOfInt(const std::vector<int> &v, int target) {
    for (size_t i = 0; i < v.size(); ++i) if (v[i] == target) return static_cast<int>(i);
    return -1;
}

inline size_t intersectCount(const std::vector<int> &a, const std::vector<int> &b) {
    size_t n = 0;
    for (int x : a)
        if (std::find(b.begin(), b.end(), x) != b.end()) ++n;
    return n;
}

inline double vecGenreNorm(const std::vector<std::string> &genres, const RecCorpus &c) {
    double s = 0.0;
    for (const auto &g : genres) { const double w = c.idfGenre(g); s += w * w; }
    return std::sqrt(s);
}

inline double vecKwNorm(const std::vector<int> &kws, const RecCorpus &c) {
    double s = 0.0;
    for (int kw : kws) { const double w = c.idfKw(kw); s += w * w; }
    return std::sqrt(s);
}

// Fast content redundancy metric in [0, 1] for MMR diversity re-ranking.
inline double contentRedundancy(const RecItem &a, const RecItem &b) {
    if (sameFranchise(a, b)) return 0.92;
    size_t inter = 0;
    for (const auto &g : a.genres)
        if (std::find(b.genres.begin(), b.genres.end(), g) != b.genres.end()) ++inter;
    const size_t uni = a.genres.size() + b.genres.size() - inter;
    double sim = uni > 0 ? (static_cast<double>(inter) / static_cast<double>(uni)) * 0.65 : 0.0;
    if (!a.directors.empty() && !b.directors.empty() && intersectCount(a.directors, b.directors) > 0) sim += 0.25;
    if (a.type == b.type && a.year > 0 && b.year > 0 && std::abs(a.year - b.year) <= 5) sim += 0.10;
    return std::min(1.0, sim);
}

}  // namespace rec_detail

// Multi-signal item-to-item similarity between a seed and candidate `candIdx` in `corpus`.
// Returns < 0 when there is no genuine thematic/collaborative/franchise/talent connection.
inline double itemSimilarity(const RecItem &seed, double seedGenreNorm, double seedKwNorm,
                             size_t candIdx, const RecCorpus &corpus) {
    const RecItem &cand = corpus.items[candIdx];
    if (seed.id == cand.id) return -1.0;
    if (!seed.tconst.empty() && seed.tconst == cand.tconst) return -1.0;
    if (!seed.catKey.empty() && seed.catKey == cand.catKey) return -1.0;

    // 1. TMDB collaborative-filtering graph (same media namespace).
    double tmdbScore = 0.0;
    if (seed.tmdbId > 0 && cand.tmdbId > 0 && seed.tmdbTv == cand.tmdbTv) {
        if (const int r = rec_detail::indexOfInt(seed.tmdbRecs, cand.tmdbId); r >= 0)
            tmdbScore += 34.0 / (1.0 + 0.12 * static_cast<double>(r));
        if (const int r = rec_detail::indexOfInt(cand.tmdbRecs, seed.tmdbId); r >= 0)
            tmdbScore += 18.0 / (1.0 + 0.12 * static_cast<double>(r));
        double simEdge = 0.0;
        if (const int r = rec_detail::indexOfInt(seed.tmdbSim, cand.tmdbId); r >= 0)
            simEdge = std::max(simEdge, 14.0 / (1.0 + 0.15 * static_cast<double>(r)));
        if (const int r = rec_detail::indexOfInt(cand.tmdbSim, seed.tmdbId); r >= 0)
            simEdge = std::max(simEdge, 10.0 / (1.0 + 0.15 * static_cast<double>(r)));
        tmdbScore += simEdge;
        // 2nd-order neighborhood overlap (shared TMDB recommendations).
        if (seed.tmdbRecs.size() >= 3 && cand.tmdbRecs.size() >= 3) {
            const size_t shared = rec_detail::intersectCount(seed.tmdbRecs, cand.tmdbRecs);
            if (shared >= 2) {
                const size_t uni = seed.tmdbRecs.size() + cand.tmdbRecs.size() - shared;
                tmdbScore += std::min(14.0, (static_cast<double>(shared) / static_cast<double>(uni)) * 40.0);
            }
        }
    }

    // 2. Franchise / collection match.
    double franchiseScore = 0.0;
    if (seed.collectionId > 0 && seed.collectionId == cand.collectionId) franchiseScore = 28.0;
    else if (sameFranchise(seed, cand)) franchiseScore = 22.0;

    // 3. IDF-weighted cosine on normalized genres (RU/EN unified).
    double genreScore = 0.0;
    if (seedGenreNorm > 0.0 && corpus.genreNorm[candIdx] > 0.0) {
        double dot = 0.0;
        for (const auto &g : seed.genres)
            if (std::find(cand.genres.begin(), cand.genres.end(), g) != cand.genres.end()) {
                const double w = corpus.idfGenre(g);
                dot += w * w;
            }
        genreScore = (dot / (seedGenreNorm * corpus.genreNorm[candIdx])) * 22.0;
    }

    // 4. IDF-weighted cosine on TMDB keywords.
    double kwScore = 0.0;
    if (seedKwNorm > 0.0 && corpus.kwNorm[candIdx] > 0.0) {
        double dot = 0.0;
        for (int kw : seed.keywords)
            if (std::find(cand.keywords.begin(), cand.keywords.end(), kw) != cand.keywords.end()) {
                const double w = corpus.idfKw(kw);
                dot += w * w;
            }
        kwScore = (dot / (seedKwNorm * corpus.kwNorm[candIdx])) * 20.0;
    }

    // 5. Creative talent (directors / showrunners / cast).
    double talentScore = 0.0;
    if (!seed.directors.empty() && !cand.directors.empty()) {
        const size_t sd = rec_detail::intersectCount(seed.directors, cand.directors);
        if (sd > 0) talentScore += std::min(20.0, 14.0 + 4.0 * static_cast<double>(sd - 1));
    }
    if (!seed.cast.empty() && !cand.cast.empty()) {
        const size_t sc = rec_detail::intersectCount(seed.cast, cand.cast);
        if (sc > 0) talentScore += std::min(12.0, 4.5 * static_cast<double>(sc));
    }

    // Hard relevance gate: must share at least one meaningful signal.
    if (tmdbScore <= 0.0 && franchiseScore <= 0.0 && genreScore <= 0.0 && kwScore <= 0.0 && talentScore <= 0.0)
        return -1.0;

    double score = tmdbScore + franchiseScore + genreScore + kwScore + talentScore;

    // 6. Media type affinity (keeps movie seeds leading with movies and series seeds with series).
    if (!seed.type.empty() && !cand.type.empty()) {
        if (seed.type == cand.type) score += 6.0;
        else if (franchiseScore <= 0.0 && tmdbScore < 12.0) score -= 6.0;
    }

    // 7. Era proximity (smooth exponential decay).
    if (seed.year > 0 && cand.year > 0) {
        const double d = static_cast<double>(std::abs(seed.year - cand.year));
        score += 6.0 * std::exp(-d / 12.0);
    }

    // 8. Cultural / original-language proximity.
    if (!seed.lang.empty() && seed.lang == cand.lang) {
        score += (seed.lang == "en") ? 1.0 : 3.0;
    }

    // 9. Bayesian IMDb quality prior + playable nudge.
    score += (recBayesImdb(cand.imdb, cand.votes) - 6.0) * 1.8;
    if (cand.available) score += 2.0;

    return score;
}

// One resolved interaction from history, watchlist, or dismissals.
struct ViewerSignal {
    RecItem item;
    double weight = 0.0;             // > 0 positive taste, < 0 negative taste
    long long latestMs = 0;
    bool canSeedBecause = false;     // eligible as a «Потому что вы смотрели X» seed
    bool strongSeed = false;         // cleared full engagement bar
    bool isWatchlist = false;
    bool isDismissed = false;
};

// Engagement weighting for one aggregated watch-history title.
// Returns {tasteWeight, canSeedBecause, strongSeed}.
struct EngagementVerdict {
    double weight = 0.0;
    bool canSeedBecause = false;
    bool strongSeed = false;
};

inline EngagementVerdict scoreHistoryEngagement(bool isSeries, int episodesTouched, int episodesFinished,
                                                double maxProgress, long long watchedMs,
                                                long long latestMs, long long nowMs) {
    EngagementVerdict v;
    const double ageDays = (latestMs > 0 && nowMs > latestMs)
                         ? static_cast<double>(nowMs - latestMs) / 86400000.0
                         : 0.0;
    // Exponential half-life of 45 days, floored at 0.35 so favorite older watches remain in the taste profile.
    const double decay = (latestMs > 0)
                       ? (0.35 + 0.65 * std::exp(-ageDays * 0.69314718056 / 45.0))
                       : 0.55;

    if (isSeries) {
        const int engagedEps = std::max(episodesFinished, (maxProgress >= 0.50 || watchedMs >= 1500000LL) ? episodesTouched : 0);
        if (engagedEps >= 1 || episodesTouched >= 2) {
            const double count = static_cast<double>(std::max(1, std::max(episodesFinished, episodesTouched)));
            const double base = std::min(1.65, 0.80 + 0.30 * std::log2(1.0 + count))
                              + std::min(0.25, static_cast<double>(std::max(0LL, watchedMs)) / 36000000.0);
            v.weight = base * decay;
            v.canSeedBecause = true;
            v.strongSeed = (episodesFinished >= 1 || episodesTouched >= 2 || maxProgress >= 0.50);
            return v;
        }
        if (maxProgress >= 0.20) {
            v.weight = 0.35 * decay;
            v.canSeedBecause = true;
            return v;
        }
    } else {
        if (episodesFinished > 0 || maxProgress >= 0.85) {
            v.weight = 1.0 * decay;
            v.canSeedBecause = true;
            v.strongSeed = true;
            return v;
        }
        if (maxProgress >= 0.50 || watchedMs >= 1800000LL) {
            v.weight = 0.72 * decay;
            v.canSeedBecause = true;
            v.strongSeed = true;
            return v;
        }
        if (maxProgress >= 0.20) {
            v.weight = 0.35 * decay;
            v.canSeedBecause = true;
            return v;
        }
    }

    // Stale early abandonment: started (3..18%), never finished, untouched for >= 7 days -> mild negative signal.
    if (episodesTouched == 1 && episodesFinished == 0 && maxProgress >= 0.03 && maxProgress <= 0.18
        && ageDays >= 7.0 && watchedMs < 900000LL) {
        v.weight = -0.30 * decay;
    }
    return v;
}

// Aggregated long-term + recent taste model for a single viewer profile.
struct TasteProfile {
    std::map<std::string, double> genreAffinity;      // canonical RU genre -> affinity in [-1, +1]
    std::unordered_map<int, double> kwAffinity;       // TMDB keyword id -> affinity
    std::unordered_map<int, double> directorAffinity; // TMDB person id -> affinity
    std::unordered_map<int, double> castAffinity;     // TMDB person id -> affinity
    std::unordered_map<int64_t, double> tmdbGraph;    // tmdbMediaKey -> aggregated collaborative score
    std::map<int, double> decadeAffinity;             // decade -> affinity in [-1, +1]
    std::map<std::string, double> langAffinity;       // ISO lang -> affinity in [-1, +1]
    double movieShare = 0.5;                          // smoothed target movie fraction in [0.35, 0.65]
    std::vector<std::string> topGenres;               // top 3 preferred genre names (for explanation)
    double totalPosWeight = 0.0;
    bool hasTaste = false;
};

inline TasteProfile buildTasteProfile(const std::vector<ViewerSignal> &signals, const RecCorpus &corpus) {
    TasteProfile tp;
    double movieW = 0.0, seriesW = 0.0;
    std::map<std::string, double> rawGenre;
    std::unordered_map<int, double> rawKw, rawDir, rawCast;
    std::unordered_map<int64_t, double> rawGraph;
    std::map<int, double> rawDecade;
    std::map<std::string, double> rawLang;

    for (const auto &s : signals) {
        if (std::abs(s.weight) < 1e-6) continue;
        const double w = s.weight;
        if (w > 0.0) {
            tp.totalPosWeight += w;
            if (s.item.type == "movie") movieW += w;
            else if (s.item.type == "series") seriesW += w;
        }
        // Genre contribution: L2-normalized IDF vector per item so multi-genre titles don't dominate
        // and distinctive genres (Sci-Fi, Fantasy, Mystery) outweigh ubiquitous Drama.
        if (!s.item.genres.empty()) {
            const double gn = rec_detail::vecGenreNorm(s.item.genres, corpus);
            if (gn > 0.0) {
                for (const auto &g : s.item.genres)
                    rawGenre[g] += w * (corpus.idfGenre(g) / gn);
            }
        }
        if (!s.item.keywords.empty()) {
            const double kn = rec_detail::vecKwNorm(s.item.keywords, corpus);
            if (kn > 0.0) {
                for (int kw : s.item.keywords)
                    rawKw[kw] += w * (corpus.idfKw(kw) / kn);
            }
        }
        for (int d : s.item.directors) rawDir[d] += w;
        for (size_t i = 0; i < s.item.cast.size(); ++i)
            rawCast[s.item.cast[i]] += w * (1.0 / (1.0 + 0.25 * static_cast<double>(i)));
        if (s.item.year >= 1900) rawDecade[(s.item.year / 10) * 10] += w;
        if (!s.item.lang.empty()) rawLang[s.item.lang] += w;

        // Aggregate TMDB collaborative edges from every signal (including off-catalog watched shows!).
        if (s.item.tmdbId > 0) {
            for (size_t i = 0; i < s.item.tmdbRecs.size(); ++i) {
                const int64_t k = tmdbMediaKey(s.item.tmdbTv, s.item.tmdbRecs[i]);
                if (k != 0) rawGraph[k] += w * (1.0 / (1.0 + 0.14 * static_cast<double>(i)));
            }
            for (size_t i = 0; i < s.item.tmdbSim.size(); ++i) {
                const int64_t k = tmdbMediaKey(s.item.tmdbTv, s.item.tmdbSim[i]);
                if (k != 0) rawGraph[k] += w * (0.45 / (1.0 + 0.18 * static_cast<double>(i)));
            }
        }
    }

    if (tp.totalPosWeight <= 0.01) return tp;
    tp.hasTaste = true;

    // Smooth type preference toward 0.50 and clamp to [0.35, 0.65] so both movies and series surface.
    const double totalType = movieW + seriesW;
    if (totalType > 0.0) {
        const double smoothed = (movieW + 1.5) / (totalType + 3.0);
        tp.movieShare = std::clamp(smoothed, 0.35, 0.65);
    }

    auto normalizeMap = [](const auto &src, auto &dst, double scaleFloor) {
        double maxAbs = scaleFloor;
        for (const auto &[k, v] : src) maxAbs = std::max(maxAbs, std::abs(v));
        for (const auto &[k, v] : src) dst[k] = std::clamp(v / maxAbs, -1.0, 1.0);
    };
    normalizeMap(rawGenre, tp.genreAffinity, 0.5);
    normalizeMap(rawKw, tp.kwAffinity, 0.4);
    normalizeMap(rawDir, tp.directorAffinity, 1.0);
    normalizeMap(rawCast, tp.castAffinity, 1.2);
    normalizeMap(rawDecade, tp.decadeAffinity, 1.0);
    normalizeMap(rawLang, tp.langAffinity, 1.0);
    // Keep TMDB graph scores scaled gently by sqrt(totalPosWeight) so multiple corroborating seeds add up.
    const double graphDenom = std::max(1.0, std::sqrt(tp.totalPosWeight));
    for (const auto &[k, v] : rawGraph) tp.tmdbGraph[k] = std::clamp(v / graphDenom, -1.0, 2.0);

    // Top 3 positive genres for shelf explanation.
    std::vector<std::pair<double, std::string>> gs;
    for (const auto &[g, a] : tp.genreAffinity) if (a > 0.12) gs.emplace_back(a, g);
    std::sort(gs.begin(), gs.end(), [](const auto &a, const auto &b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    for (size_t i = 0; i < gs.size() && i < 3; ++i) tp.topGenres.push_back(gs[i].second);

    return tp;
}

struct TasteEval {
    double tasteRaw = 0.0;    // raw personal taste fit
    double tasteNorm = 0.0;   // smooth bounded [-1, +1] for HomeFeed blending
    double forYouScore = 0.0; // taste + Bayesian quality prior for «Для вас»
};

inline TasteEval evaluateTaste(const TasteProfile &tp, size_t candIdx, const RecCorpus &corpus) {
    TasteEval ev;
    const RecItem &cand = corpus.items[candIdx];
    const double qual = (recBayesImdb(cand.imdb, cand.votes) - 6.2) * 3.2;
    if (!tp.hasTaste) {
        ev.forYouScore = qual;
        return ev;
    }

    // 1. TMDB collaborative graph hit from viewer's watched titles.
    double tmdbSig = 0.0;
    if (const int64_t tk = cand.tmdbKey(); tk != 0) {
        if (auto it = tp.tmdbGraph.find(tk); it != tp.tmdbGraph.end())
            tmdbSig = std::clamp(it->second * 20.0, -14.0, 30.0);
    }

    // 2. Genre fit (IDF-weighted dot product normalized by candidate's genre norm).
    double genreSig = 0.0;
    if (corpus.genreNorm[candIdx] > 0.0) {
        double dot = 0.0;
        for (const auto &g : cand.genres) {
            if (auto it = tp.genreAffinity.find(g); it != tp.genreAffinity.end())
                dot += corpus.idfGenre(g) * it->second;
        }
        genreSig = std::clamp((dot / corpus.genreNorm[candIdx]) * 20.0, -12.0, 24.0);
    }

    // 3. TMDB keyword fit.
    double kwSig = 0.0;
    if (corpus.kwNorm[candIdx] > 0.0) {
        double dot = 0.0;
        for (int kw : cand.keywords) {
            if (auto it = tp.kwAffinity.find(kw); it != tp.kwAffinity.end())
                dot += corpus.idfKw(kw) * it->second;
        }
        kwSig = std::clamp((dot / corpus.kwNorm[candIdx]) * 18.0, -8.0, 16.0);
    }

    // 4. Favorite directors/creators and actors.
    double talentSig = 0.0;
    for (int d : cand.directors)
        if (auto it = tp.directorAffinity.find(d); it != tp.directorAffinity.end())
            talentSig += it->second * 9.0;
    for (int a : cand.cast)
        if (auto it = tp.castAffinity.find(a); it != tp.castAffinity.end())
            talentSig += it->second * 3.2;
    talentSig = std::clamp(talentSig, -5.0, 14.0);

    // 5. Era + language fit.
    double eraSig = 0.0;
    if (cand.year >= 1900)
        if (auto it = tp.decadeAffinity.find((cand.year / 10) * 10); it != tp.decadeAffinity.end())
            eraSig = it->second * 4.5;
    double langSig = 0.0;
    if (!cand.lang.empty())
        if (auto it = tp.langAffinity.find(cand.lang); it != tp.langAffinity.end())
            langSig = it->second * 3.0;

    ev.tasteRaw = tmdbSig + genreSig + kwSig + talentSig + eraSig + langSig;
    ev.tasteNorm = std::tanh(ev.tasteRaw / 22.0);
    ev.forYouScore = ev.tasteRaw + qual;
    return ev;
}

namespace rec_detail {

// Diversity-aware selection: top `anchors` by greedy MMR, rest by score-weighted daily sampling
// from the top `poolCap` candidates, respecting franchise caps, external series_index caps, and
// optional movie/series balance.
struct PickConfig {
    size_t limit = 20;
    size_t anchors = 5;
    size_t poolCap = 45;
    size_t maxPerFranchise = 2;
    size_t maxExternal = static_cast<size_t>(-1);
    size_t maxMovies = static_cast<size_t>(-1);
    size_t maxSeries = static_cast<size_t>(-1);
    double mmrLambda = 0.78;
};

inline std::vector<size_t> selectDiverse(std::vector<std::pair<size_t, double>> scored,
                                         const RecCorpus &corpus,
                                         std::set<std::string> &usedIds,
                                         FeedRng *rng,
                                         const PickConfig &cfg) {
    scored.erase(std::remove_if(scored.begin(), scored.end(), [&](const auto &p) {
        return usedIds.count(corpus.items[p.first].id) > 0;
    }), scored.end());
    if (scored.empty()) return {};

    std::stable_sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) {
        return a.second > b.second;
    });
    // Stratified pool cap: never let a large series_index pool crowd native catalog items out of the
    // candidate window before `maxExternal` / movie-series quotas are applied.
    {
        const size_t extBudget = (cfg.maxExternal == static_cast<size_t>(-1))
                               ? cfg.poolCap
                               : std::min(cfg.poolCap, std::max<size_t>(cfg.maxExternal * 3, cfg.maxExternal + 8));
        const size_t natBudget = cfg.poolCap;
        std::vector<std::pair<size_t, double>> strat;
        strat.reserve(std::min(scored.size(), natBudget + extBudget));
        size_t natN = 0, extN = 0;
        for (const auto &p : scored) {
            const bool ext = corpus.items[p.first].fromSeriesIndex;
            if (ext) {
                if (extN >= extBudget) continue;
                ++extN;
            } else {
                if (natN >= natBudget) continue;
                ++natN;
            }
            strat.push_back(p);
            if (natN >= natBudget && extN >= extBudget) break;
        }
        scored = std::move(strat);
    }
    if (scored.empty()) return {};

    const double maxSc = scored.front().second;
    const double minSc = scored.back().second;
    const double span = std::max(1.0, maxSc - minSc);

    std::vector<size_t> chosen;
    std::map<std::string, size_t> franchiseCounts;
    size_t extUsed = 0, movUsed = 0, serUsed = 0;

    auto canTake = [&](size_t idx, bool strictType) {
        const RecItem &it = corpus.items[idx];
        if (it.fromSeriesIndex && extUsed >= cfg.maxExternal) return false;
        const std::string fk = franchiseBucketKey(it);
        if (!fk.empty() && franchiseCounts[fk] >= cfg.maxPerFranchise) return false;
        if (strictType) {
            if (it.type == "movie" && movUsed >= cfg.maxMovies) return false;
            if (it.type == "series" && serUsed >= cfg.maxSeries) return false;
        }
        return true;
    };
    auto take = [&](size_t idx) {
        const RecItem &it = corpus.items[idx];
        chosen.push_back(idx);
        usedIds.insert(it.id);
        const std::string fk = franchiseBucketKey(it);
        if (!fk.empty()) ++franchiseCounts[fk];
        if (it.fromSeriesIndex) ++extUsed;
        if (it.type == "movie") ++movUsed;
        else if (it.type == "series") ++serUsed;
    };

    std::vector<bool> taken(scored.size(), false);

    // Phase 1: Greedy MMR for the top `anchors` slots (or all slots when rng == nullptr, e.g. /api/similar).
    const size_t mmrCount = rng ? std::min(cfg.anchors, cfg.limit) : cfg.limit;
    for (size_t step = 0; step < mmrCount && chosen.size() < cfg.limit; ++step) {
        auto pickBest = [&](bool strictType) -> int {
            int bestI = -1;
            double bestVal = -1e9;
            for (size_t i = 0; i < scored.size(); ++i) {
                if (taken[i] || !canTake(scored[i].first, strictType)) continue;
                const double normRel = (scored[i].second - minSc) / span;
                double maxRed = 0.0;
                for (size_t prev : chosen)
                    maxRed = std::max(maxRed, contentRedundancy(corpus.items[scored[i].first], corpus.items[prev]));
                const double val = cfg.mmrLambda * normRel - (1.0 - cfg.mmrLambda) * maxRed;
                if (val > bestVal) { bestVal = val; bestI = static_cast<int>(i); }
            }
            return bestI;
        };
        int bi = pickBest(true);
        if (bi < 0) bi = pickBest(false);
        if (bi < 0) break;
        taken[static_cast<size_t>(bi)] = true;
        take(scored[static_cast<size_t>(bi)].first);
    }

    // Phase 2: Daily weighted sampling without replacement from the remaining pool.
    while (rng && chosen.size() < cfg.limit) {
        auto sampleOne = [&](bool strictType) -> int {
            std::vector<std::pair<size_t, double>> avail;
            double total = 0.0;
            for (size_t i = 0; i < scored.size(); ++i) {
                if (taken[i] || !canTake(scored[i].first, strictType)) continue;
                const double normRel = (scored[i].second - minSc) / span;
                const double w = 0.15 + normRel * normRel * 4.0;
                avail.emplace_back(i, w);
                total += w;
            }
            if (avail.empty() || total <= 0.0) return -1;
            double r = rng->uniform() * total;
            size_t k = 0;
            for (; k + 1 < avail.size(); ++k) { r -= avail[k].second; if (r < 0) break; }
            return static_cast<int>(avail[k].first);
        };
        int si = sampleOne(true);
        if (si < 0) si = sampleOne(false);
        if (si < 0) break;
        taken[static_cast<size_t>(si)] = true;
        take(scored[static_cast<size_t>(si)].first);
    }

    return chosen;
}

inline bool seedsTooSimilar(const RecItem &a, const RecItem &b) {
    if (sameFranchise(a, b)) return true;
    if (a.type == b.type && !a.genres.empty() && !b.genres.empty()) {
        size_t inter = 0;
        for (const auto &g : a.genres)
            if (std::find(b.genres.begin(), b.genres.end(), g) != b.genres.end()) ++inter;
        const size_t uni = a.genres.size() + b.genres.size() - inter;
        const double jac = uni > 0 ? static_cast<double>(inter) / static_cast<double>(uni) : 0.0;
        const bool closeEra = (a.year <= 0 || b.year <= 0 || std::abs(a.year - b.year) <= 12);
        if (jac >= 0.80 && closeEra) return true;
    }
    return false;
}

}  // namespace rec_detail

// Combined output of composing a viewer's daily discovery feed (/api/recommendations + HomeFeed).
struct ViewerFeedResult {
    nlohmann::json recRows = nlohmann::json::array();   // «Для вас» + «Потому что вы смотрели X»
    nlohmann::json homeRows = nlohmann::json::array();  // balanced HomeFeed shelves (no dupes with recRows)
    std::set<std::string> injectedSeriesIds;            // series_index IDs placed on any shelf -> inject into /api/catalog
};

// Compose BOTH /api/recommendations and HomeFeed shelves consistently from one shared state, so:
//   * zero cards repeat between «Для вас», «Потому что вы смотрели X» and HomeFeed discovery shelves;
//   * every series_index card placed on any shelf is reported in `injectedSeriesIds` for /api/catalog.
inline ViewerFeedResult composeViewerFeed(const nlohmann::json &catalogTitles,
                                          const nlohmann::json &staticRows,
                                          const std::vector<RecItem> &seriesPool,
                                          const RecFeatureSnapshot *recMeta,
                                          const std::vector<ViewerSignal> &signals,
                                          const std::set<std::string> &excludeIds,
                                          const std::set<std::string> &excludeTconsts,
                                          const std::set<std::string> &excludeCatKeys,
                                          uint64_t daySeed,
                                          bool composeHome = true) {
    ViewerFeedResult res;
    const RecCorpus corpus = RecCorpus::build(catalogTitles, seriesPool, recMeta, /*playableOnly=*/true);
    const TasteProfile tp = buildTasteProfile(signals, corpus);

    auto isExcluded = [&](const RecItem &it) {
        if (excludeIds.count(it.id) > 0) return true;
        if (!it.tconst.empty() && excludeTconsts.count(it.tconst) > 0) return true;
        if (!it.catKey.empty() && excludeCatKeys.count(it.catKey) > 0) return true;
        return false;
    };

    // Precompute taste evaluations for all eligible candidates once (O(N), < 1 ms).
    std::vector<TasteEval> evals(corpus.items.size());
    std::unordered_map<std::string, double> tasteById;
    if (tp.hasTaste) {
        for (size_t i = 0; i < corpus.items.size(); ++i) {
            evals[i] = evaluateTaste(tp, i, corpus);
            tasteById.emplace(corpus.items[i].id, evals[i].tasteNorm);
        }
    }

    std::set<std::string> used;
    auto trackInjected = [&](size_t idx) {
        if (corpus.items[idx].fromSeriesIndex) res.injectedSeriesIds.insert(corpus.items[idx].id);
    };

    // ---- 1. «Для вас» (whole-taste-profile personalized shelf) ----
    FeedRng recRng(daySeed ^ 0x5EEDULL);
    if (tp.hasTaste) {
        std::vector<std::pair<size_t, double>> scored;
        scored.reserve(corpus.items.size());
        for (size_t i = 0; i < corpus.items.size(); ++i) {
            if (isExcluded(corpus.items[i])) continue;
            // Require positive personal fit (avoid filling «Для вас» with purely disliked titles).
            if (evals[i].tasteRaw <= 0.5) continue;
            scored.emplace_back(i, evals[i].forYouScore);
        }
        if (scored.size() >= 6) {
            rec_detail::PickConfig cfg;
            cfg.limit = 20;
            cfg.anchors = 4;
            cfg.poolCap = 60;
            cfg.maxPerFranchise = 2;
            cfg.maxExternal = 7;   // rich series_index discoveries without drowning out movies
            cfg.maxMovies = std::max<size_t>(6, static_cast<size_t>(std::round(20.0 * tp.movieShare)));
            cfg.maxSeries = std::max<size_t>(6, 20 - cfg.maxMovies + 2);
            const auto picked = rec_detail::selectDiverse(std::move(scored), corpus, used, &recRng, cfg);
            if (picked.size() >= 6) {
                nlohmann::json items = nlohmann::json::array();
                for (size_t idx : picked) { items.push_back(corpus.items[idx].id); trackInjected(idx); }
                std::string reason = "По вашему вкусу";
                if (!tp.topGenres.empty()) {
                    reason += ": ";
                    for (size_t i = 0; i < tp.topGenres.size(); ++i) {
                        if (i) reason += ", ";
                        reason += tp.topGenres[i];
                    }
                }
                res.recRows.push_back(nlohmann::json{
                    {"key", "for_you"},
                    {"title", "Для вас"},
                    {"reason", reason},
                    {"items", std::move(items)}
                });
            }
        }
    }

    // ---- 2. «Потому что вы смотрели «X»» (up to 3 diverse watched seeds, including off-catalog!) ----
    {
        std::vector<const ViewerSignal *> strongSeeds, softSeeds;
        for (const auto &s : signals) {
            if (!s.canSeedBecause || s.item.title.empty()) continue;
            // Needs at least genres or TMDB features or franchise to compute meaningful similarity.
            if (s.item.genres.empty() && s.item.tmdbId <= 0 && s.item.collKey.empty()) continue;
            if (s.strongSeed) strongSeeds.push_back(&s);
            else softSeeds.push_back(&s);
        }
        auto sortSeeds = [](std::vector<const ViewerSignal *> &v) {
            // Most recent & strongest engagement first.
            std::stable_sort(v.begin(), v.end(), [](const ViewerSignal *a, const ViewerSignal *b) {
                if (a->latestMs != b->latestMs) return a->latestMs > b->latestMs;
                return a->weight > b->weight;
            });
        };
        sortSeeds(strongSeeds);
        sortSeeds(softSeeds);
        std::vector<const ViewerSignal *> seedPool = !strongSeeds.empty() ? std::move(strongSeeds) : std::move(softSeeds);

        // Most recent strong seed leads; rotate the next up-to-8 seeds daily so shelves stay fresh.
        if (seedPool.size() > 2) {
            const size_t rotEnd = std::min<size_t>(seedPool.size(), 9);
            std::vector<const ViewerSignal *> rest(seedPool.begin() + 1, seedPool.begin() + static_cast<long>(rotEnd));
            for (size_t i = rest.size(); i > 1; --i) std::swap(rest[i - 1], rest[recRng.below(i)]);
            std::vector<const ViewerSignal *> rotated{seedPool.front()};
            rotated.insert(rotated.end(), rest.begin(), rest.end());
            for (size_t i = rotEnd; i < seedPool.size(); ++i) rotated.push_back(seedPool[i]);
            seedPool = std::move(rotated);
        }

        // Try to include both movie and series seeds if the viewer engaged with both.
        std::vector<const RecItem *> emittedSeeds;
        auto tryEmitSeed = [&](const ViewerSignal *sp) -> bool {
            const RecItem &seed = sp->item;
            for (const RecItem *prev : emittedSeeds)
                if (rec_detail::seedsTooSimilar(*prev, seed)) return false;

            const double sgn = rec_detail::vecGenreNorm(seed.genres, corpus);
            const double skn = rec_detail::vecKwNorm(seed.keywords, corpus);
            std::vector<std::pair<size_t, double>> cand;
            cand.reserve(corpus.items.size());
            for (size_t i = 0; i < corpus.items.size(); ++i) {
                if (isExcluded(corpus.items[i]) || used.count(corpus.items[i].id)) continue;
                double sc = itemSimilarity(seed, sgn, skn, i, corpus);
                if (sc <= 0.0) continue;
                // Gentle taste consistency nudge (avoid surfacing something from a dismissed cluster).
                if (tp.hasTaste) sc += evals[i].tasteNorm * 3.5;
                if (sc > 0.0) cand.emplace_back(i, sc);
            }
            if (cand.size() < 4) return false;

            rec_detail::PickConfig cfg;
            cfg.limit = 20;
            cfg.anchors = 5;
            cfg.poolCap = 45;
            cfg.maxPerFranchise = 2;
            cfg.maxExternal = (seed.type == "series") ? 12 : 4;
            const auto picked = rec_detail::selectDiverse(std::move(cand), corpus, used, &recRng, cfg);
            if (picked.size() < 4) return false;

            nlohmann::json items = nlohmann::json::array();
            for (size_t idx : picked) { items.push_back(corpus.items[idx].id); trackInjected(idx); }
            res.recRows.push_back(nlohmann::json{
                {"key", "because_" + seed.id},
                {"seedId", seed.id},
                {"title", "Потому что вы смотрели «" + seed.title + "»"},
                {"reason", "Похоже по теме, жанрам и зрительским оценкам на «" + seed.title + "»"},
                {"items", std::move(items)}
            });
            emittedSeeds.push_back(&seed);
            return true;
        };

        int emitted = 0;
        std::set<const ViewerSignal *> attempted;
        // Pass 1: emit the first seed, then prefer a seed of the opposite media type for slot 2 if available.
        for (const ViewerSignal *sp : seedPool) {
            if (emitted >= 3) break;
            if (emitted == 1 && !emittedSeeds.empty()) {
                const std::string wantOther = (emittedSeeds.front()->type == "series") ? "movie" : "series";
                const ViewerSignal *otherPick = nullptr;
                for (const ViewerSignal *cand : seedPool) {
                    if (attempted.count(cand) || cand->item.type != wantOther) continue;
                    otherPick = cand;
                    break;
                }
                if (otherPick) {
                    attempted.insert(otherPick);
                    if (tryEmitSeed(otherPick)) ++emitted;
                }
            }
            if (emitted >= 3) break;
            if (!attempted.insert(sp).second) continue;
            if (tryEmitSeed(sp)) ++emitted;
        }
    }

    // ---- 3. Balanced HomeFeed (sharing `used` so zero cards repeat!) ----
    if (composeHome) {
        HomeFeedExtras extras;
        extras.alreadyUsed = used;
        extras.excludeTconsts = excludeTconsts;
        extras.hasTaste = tp.hasTaste;
        extras.genreAffinity = tp.genreAffinity;
        extras.decadeAffinity = tp.decadeAffinity;
        if (tp.hasTaste) {
            extras.tasteBonus = [&tasteById](const FeedTitle &ft) -> double {
                auto it = tasteById.find(ft.id);
                return it == tasteById.end() ? 0.0 : it->second;
            };
        }
        // Pass series_index candidates from corpus into HomeFeedExtras.
        for (const auto &it : corpus.items) {
            if (!it.fromSeriesIndex) continue;
            if (isExcluded(it)) continue;
            FeedTitle ft;
            ft.id = it.id;
            ft.type = "series";
            ft.imdb = it.imdb;
            ft.votes = it.votes;
            ft.year = it.year;
            ft.genres = it.genres;
            ft.tconst = it.tconst;
            ft.fromSeriesIndex = true;
            extras.extraCandidates.push_back(std::move(ft));
        }
        std::set<std::string> homePlaced;
        extras.usedOut = &homePlaced;
        res.homeRows = composeHomeRows(catalogTitles, staticRows, excludeIds, daySeed, extras);
        for (const auto &id : homePlaced) {
            auto it = corpus.byId.find(id);
            if (it != corpus.byId.end() && corpus.items[it->second].fromSeriesIndex)
                res.injectedSeriesIds.insert(id);
        }
    }

    return res;
}

// Content + TMDB hybrid ranking for GET /api/similar?id=...
inline nlohmann::json rankSimilarTitles(const RecItem &seedIn,
                                        const nlohmann::json &catalogTitles,
                                        const RecFeatureSnapshot *recMeta,
                                        const std::set<std::string> &excludeIds = {},
                                        const std::set<std::string> &excludeTconsts = {},
                                        const std::set<std::string> &excludeCatKeys = {},
                                        size_t limit = 16) {
    RecItem seed = seedIn;
    finalizeItemKeys(seed);
    applyTmdbFeatures(seed, recMeta);

    const std::vector<RecItem> noExtra;
    const RecCorpus corpus = RecCorpus::build(catalogTitles, noExtra, recMeta, /*playableOnly=*/false);
    const double sgn = rec_detail::vecGenreNorm(seed.genres, corpus);
    const double skn = rec_detail::vecKwNorm(seed.keywords, corpus);

    std::vector<std::pair<size_t, double>> scored;
    scored.reserve(corpus.items.size());
    for (size_t i = 0; i < corpus.items.size(); ++i) {
        const RecItem &c = corpus.items[i];
        if (excludeIds.count(c.id)) continue;
        if (!c.tconst.empty() && excludeTconsts.count(c.tconst)) continue;
        if (!c.catKey.empty() && excludeCatKeys.count(c.catKey)) continue;
        const double sc = itemSimilarity(seed, sgn, skn, i, corpus);
        if (sc > 0.0) scored.emplace_back(i, sc);
    }

    std::set<std::string> used;
    rec_detail::PickConfig cfg;
    cfg.limit = limit;
    cfg.anchors = limit;
    cfg.poolCap = std::max<size_t>(limit * 3, 48);
    cfg.maxPerFranchise = 3;   // sequels belong at the top of «Похожее»
    cfg.mmrLambda = 0.84;      // prioritize closeness on a title page while avoiding clutter
    const auto picked = rec_detail::selectDiverse(std::move(scored), corpus, used, /*rng=*/nullptr, cfg);

    nlohmann::json items = nlohmann::json::array();
    for (size_t idx : picked) items.push_back(corpus.items[idx].id);
    return items;
}

}  // namespace umpgw
