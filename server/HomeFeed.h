#pragma once
// THE HOME FEED, COMPOSED PER DAY. The catalog snapshot carries static shelves — "Сейчас доступно",
// "Популярное у вас", the IMDb charts, ten genre charts, five "<genre> · доступно" rows — every one of
// them the same best-first list on every visit, and the same titles in most of them: measured on the
// live catalog, 21 shelves showed 281 distinct titles, 46 of them four or more times, the top three in
// NINE shelves each («Властелин колец», «Бойцовский клуб»...). The user's words: «там всё время одно и
// то же».
//
// This composes the shelves at SERVE time from the snapshot's titles (plus optional playable
// series_index candidates and viewer taste signals from Recommendations.h):
//   * a seed per (profile, calendar day): the feed is stable while you browse tonight and different
//     tomorrow — reshuffling on every return to Home would move the card you were about to open;
//   * what the viewer has already touched (any history entry, canonical tconst, or dismissed card) is
//     left out of discovery shelves — it is on «Продолжить» already, and a finished film is not a discovery;
//   * each shelf keeps a few best-first ANCHORS and fills the rest by weighted random sampling from a
//     larger pool (blending Bayesian rating quality with the viewer's taste profile when present), and a
//     title is placed in ONE shelf per day — including across /api/recommendations — so nothing repeats;
//   * balanced discovery: with a taste profile, «Выбор дня», «Популярное у вас», «Сегодня в жанре»,
//     «Из NN-х», «Незаслуженно малоизвестное» and «Сериалы, которые вы ещё не начинали» tilt toward the
//     viewer's affinities while keeping an exploratory genre shelf, «Наугад» and IMDb charts for serendipity.
// Library shelves (Jellyfin, Plex, music...) and «Новинки недели» pass through untouched; the IMDb
// chart shelves keep their first six and shuffle the rest. Shelf shape is unchanged — {key, title,
// items} — so no client needs to change for this.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace umpgw {

// splitmix64: small, deterministic, good enough for shuffling shelves.
struct FeedRng {
    uint64_t s;
    explicit FeedRng(uint64_t seed) : s(seed ^ 0x9E3779B97F4A7C15ULL) {}
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    double uniform() { return (next() >> 11) * (1.0 / 9007199254740992.0); }   // [0, 1)
    size_t below(size_t n) { return n == 0 ? 0 : static_cast<size_t>(next() % n); }
};

inline uint64_t fnv1a(const std::string &s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    return h;
}

// One seed per profile and LOCAL calendar day (the day rolls over at the machine's midnight).
inline uint64_t feedSeed(const std::string &profile, long long nowMs) {
    const std::time_t t = static_cast<std::time_t>(nowMs / 1000);
    std::tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    const uint64_t day = static_cast<uint64_t>(lt.tm_year * 1000 + lt.tm_yday);
    return fnv1a(profile) ^ (day * 0x9E3779B97F4A7C15ULL);
}

// Lowercase ASCII + Russian UTF-8 Cyrillic (А-Я, Ё) and trim ASCII whitespace.
inline std::string foldGenreLower(const std::string &raw) {
    size_t b = 0, e = raw.size();
    while (b < e && std::isspace(static_cast<unsigned char>(raw[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(raw[e - 1]))) --e;
    std::string low;
    low.reserve(e - b);
    for (size_t i = b; i < e; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) {
            low += static_cast<char>(std::tolower(c));
        } else if (c == 0xD0 && i + 1 < e) {
            const unsigned char n = static_cast<unsigned char>(raw[i + 1]);
            if (n >= 0x90 && n <= 0x9F) {        // А-П -> а-п
                low += '\xD0'; low += static_cast<char>(n + 0x20); ++i;
            } else if (n >= 0xA0 && n <= 0xAF) { // Р-Я -> р-я
                low += '\xD1'; low += static_cast<char>(n - 0x20); ++i;
            } else if (n == 0x81) {              // Ё -> ё
                low += '\xD1'; low += '\x91'; ++i;
            } else {
                low += static_cast<char>(c);
            }
        } else {
            low += static_cast<char>(c);
        }
    }
    return low;
}

// Genre names arrive in two languages and several sources (IMDb EN, TMDB EN, umedia RU, CDN folders).
// Fold every known spelling into one canonical Russian label; unknown names stay as they came.
inline std::string genreLabel(const std::string &raw) {
    static const std::map<std::string, std::string> kMap = {
        {"drama", "Драма"}, {"драма", "Драма"}, {"драмы", "Драма"},
        {"adventure", "Приключения"}, {"приключения", "Приключения"},
        {"action", "Боевик"}, {"боевик", "Боевик"}, {"боевики", "Боевик"}, {"экшен", "Боевик"},
        {"crime", "Криминал"}, {"криминал", "Криминал"},
        {"comedy", "Комедия"}, {"комедия", "Комедия"}, {"комедии", "Комедия"}, {"юмор", "Комедия"},
        {"thriller", "Триллер"}, {"триллер", "Триллер"}, {"триллеры", "Триллер"},
        {"animation", "Мультфильм"}, {"мультфильм", "Мультфильм"}, {"мультфильмы", "Мультфильм"}, {"анимация", "Мультфильм"},
        {"anime", "Аниме"}, {"аниме", "Аниме"},
        {"fantasy", "Фэнтези"}, {"фэнтези", "Фэнтези"},
        {"sci-fi", "Фантастика"}, {"science fiction", "Фантастика"}, {"фантастика", "Фантастика"},
        {"horror", "Ужасы"}, {"ужасы", "Ужасы"},
        {"mystery", "Детектив"}, {"детектив", "Детектив"}, {"детективы", "Детектив"},
        {"romance", "Мелодрама"}, {"мелодрама", "Мелодрама"}, {"мелодрамы", "Мелодрама"},
        {"family", "Семейный"}, {"семейный", "Семейный"}, {"семейное", "Семейный"}, {"семейные", "Семейный"},
        {"kids", "Семейный"}, {"детское", "Семейный"}, {"детский", "Семейный"},
        {"biography", "Биография"}, {"биография", "Биография"},
        {"history", "История"}, {"история", "История"}, {"исторический", "История"}, {"исторические", "История"},
        {"war", "Военный"}, {"военный", "Военный"}, {"военное", "Военный"}, {"военные", "Военный"},
        {"documentary", "Документальный"}, {"документальный", "Документальный"}, {"документальное", "Документальный"}, {"документальные", "Документальный"},
        {"musical", "Мюзикл"}, {"мюзикл", "Мюзикл"},
        {"music", "Музыка"}, {"музыка", "Музыка"},
        {"western", "Вестерн"}, {"вестерн", "Вестерн"},
        {"sport", "Спорт"}, {"спорт", "Спорт"}, {"спортивный", "Спорт"},
        {"реальное тв", "Реальное ТВ"}, {"reality-tv", "Реальное ТВ"}, {"reality", "Реальное ТВ"}, {"реалити", "Реальное ТВ"},
    };
    const std::string low = foldGenreLower(raw);
    if (low.empty()) return {};
    if (auto it = kMap.find(low); it != kMap.end()) return it->second;
    // Trim whitespace on unknown labels, keeping original case ("Noir" -> "Noir").
    size_t b = 0, e = raw.size();
    while (b < e && std::isspace(static_cast<unsigned char>(raw[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(raw[e - 1]))) --e;
    return raw.substr(b, e - b);
}

// Like genreLabel(), but splits TMDB TV compound genres ("Sci-Fi & Fantasy", "Action & Adventure",
// "War & Politics") into their canonical Russian components.
inline std::vector<std::string> genreLabels(const std::string &raw) {
    const std::string low = foldGenreLower(raw);
    if (low == "sci-fi & fantasy") return {"Фантастика", "Фэнтези"};
    if (low == "action & adventure") return {"Боевик", "Приключения"};
    if (low == "war & politics") return {"Военный", "Драма"};
    const std::string one = genreLabel(raw);
    if (one.empty()) return {};
    return {one};
}

// Split comma/semicolon-separated genre strings ("драма, фантастика, триллер") into unique canonical labels.
inline std::vector<std::string> splitGenreCsv(const std::string &csv) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    size_t i = 0;
    while (i < csv.size()) {
        size_t j = csv.find_first_of(",;/", i);
        if (j == std::string::npos) j = csv.size();
        for (const auto &l : genreLabels(csv.substr(i, j - i)))
            if (!l.empty() && seen.insert(l).second) out.push_back(l);
        i = (j == csv.size()) ? j : j + 1;
    }
    return out;
}

struct FeedTitle {
    std::string id, type;
    double imdb = 0.0, votes = 0.0;
    int year = 0;
    std::vector<std::string> genres;   // normalised labels
    std::string tconst;                // IMDb tconst (optional)
    bool fromSeriesIndex = false;      // injected from playable Umedia series_index.json
};

// Optional viewer personalization and extra playable candidates for composeHomeRows().
// Default-constructed (all empty, hasTaste=false) reproduces the exact unpersonalized daily feed.
struct HomeFeedExtras {
    std::vector<FeedTitle> extraCandidates;               // playable series_index candidates
    std::set<std::string> alreadyUsed;                    // IDs already shown on /api/recommendations shelves
    std::set<std::string> excludeTconsts;                 // watched/dismissed IMDb tconsts (canonical dedup)
    std::function<double(const FeedTitle &)> tasteBonus;  // viewer affinity in [-1.0, +1.0]
    std::map<std::string, double> genreAffinity;          // canonical genre -> affinity
    std::map<int, double> decadeAffinity;                 // decade (e.g. 2010) -> affinity
    bool hasTaste = false;
    std::set<std::string> *usedOut = nullptr;             // optional output: all discovery IDs placed
};

// The audio libraries: YouTube Music, a music server, local music, podcasts, audiobooks (the `source`
// their titles carry). An album or a feed is listed as a "series" whose tracks are the episodes, and is
// as `available` as any film — so once YouTube Music was in the catalog its albums qualified for «Выбор
// дня», for «Сериалы, которые вы ещё не начинали», and (all of them being first seen at once) for
// «Новинки недели». They have shelves of their own, and the «Музыка» tab; the video shelves composed
// here leave them out.
inline bool isAudioSource(const std::string &source) {
    static const std::set<std::string> kAudio = {"ytmusic", "subsonic", "music", "podcast", "audiobookshelf"};
    return kAudio.count(source) > 0;
}

inline std::vector<FeedTitle> feedTitles(const nlohmann::json &titles) {
    std::vector<FeedTitle> out;
    if (!titles.is_object()) return out;
    for (const auto &[id, t] : titles.items()) {
        if (!t.is_object() || !t.value("available", false)) continue;
        if (isAudioSource(t.value("source", std::string()))) continue;   // see isAudioSource
        FeedTitle ft;
        ft.id = id;
        ft.type = t.value("type", std::string());
        ft.imdb = t.value("imdb", 0.0);
        ft.votes = t.value("imdbVotes", 0.0);
        ft.year = t.value("year", 0);
        ft.tconst = t.value("imdbId", std::string());
        if (ft.tconst.empty() && id.rfind("imdb_tt", 0) == 0) ft.tconst = id.substr(5);
        if (t.contains("genres") && t["genres"].is_array()) {
            std::set<std::string> seen;
            for (const auto &g : t["genres"])
                if (g.is_string())
                    for (const auto &l : genreLabels(g.get<std::string>()))
                        if (!l.empty() && seen.insert(l).second) ft.genres.push_back(l);
        }
        out.push_back(std::move(ft));
    }
    std::sort(out.begin(), out.end(), [](const FeedTitle &a, const FeedTitle &b) { return a.id < b.id; });   // order-independent input
    return out;
}

namespace feed_detail {

inline double popScore(const FeedTitle &t) { return std::log10(t.votes + 10.0) * 2.0 + t.imdb; }
inline double ratingWeight(const FeedTitle &t) { const double r = std::max(0.0, t.imdb - 4.0); return 0.2 + r * r; }
// Bayesian-damped IMDb score (prevents obscure low-vote titles from beating established hits).
inline double bayesRating(const FeedTitle &t) {
    if (t.imdb <= 0.0) return 6.0;
    if (t.votes <= 0.0) return t.imdb;
    constexpr double kPrior = 6.8, kMinVotes = 5000.0;
    return (t.votes * t.imdb + kMinVotes * kPrior) / (t.votes + kMinVotes);
}

// Up to `count` ids: the first `anchors` best (by `score`) in order, then a weighted draw without
// replacement from the rest (`weight`). Everything placed goes into `used`, and nothing in `used` is
// placed again — one shelf per title per day. `maxExternal` bounds how many `fromSeriesIndex` titles
// can land in one mixed shelf so movies are never crowded out by the large series_index pool
// (SIZE_MAX = unlimited, used for «Сериалы, которые вы ещё не начинали»).
template <class ScoreFn, class WeightFn>
inline nlohmann::json pickEx(std::vector<const FeedTitle *> cands, size_t count, size_t anchors,
                             ScoreFn score, bool useScore, WeightFn weight, bool useWeight,
                             std::set<std::string> &used, FeedRng &rng,
                             size_t maxExternal = static_cast<size_t>(-1),
                             size_t maxAnchorExternal = static_cast<size_t>(-1)) {
    nlohmann::json items = nlohmann::json::array();
    cands.erase(std::remove_if(cands.begin(), cands.end(), [&](const FeedTitle *t) { return used.count(t->id) > 0; }), cands.end());
    if (useScore) {
        std::stable_sort(cands.begin(), cands.end(), [&](const FeedTitle *a, const FeedTitle *b) {
            return score(*a) > score(*b);
        });
    }
    size_t extUsed = 0;
    std::vector<const FeedTitle *> rest;
    rest.reserve(cands.size());
    for (const FeedTitle *t : cands) {
        const bool isExt = t->fromSeriesIndex;
        if (items.size() < anchors && items.size() < count) {
            if (!isExt || (extUsed < maxExternal && extUsed < maxAnchorExternal)) {
                items.push_back(t->id);
                used.insert(t->id);
                if (isExt) ++extUsed;
                continue;
            }
        }
        rest.push_back(t);
    }
    while (!rest.empty() && items.size() < count) {
        // Drop remaining external items once the shelf's external quota is full.
        if (extUsed >= maxExternal) {
            rest.erase(std::remove_if(rest.begin(), rest.end(), [](const FeedTitle *t) { return t->fromSeriesIndex; }), rest.end());
            if (rest.empty()) break;
        }
        double total = 0.0;
        for (const FeedTitle *t : rest) total += useWeight ? std::max(0.01, weight(*t)) : 1.0;
        double r = rng.uniform() * total;
        size_t k = 0;
        for (; k + 1 < rest.size(); ++k) {
            r -= useWeight ? std::max(0.01, weight(*rest[k])) : 1.0;
            if (r < 0) break;
        }
        items.push_back(rest[k]->id);
        used.insert(rest[k]->id);
        if (rest[k]->fromSeriesIndex) ++extUsed;
        rest.erase(rest.begin() + static_cast<long>(k));
    }
    return items;
}

inline nlohmann::json row(const std::string &key, const std::string &title, nlohmann::json items) {
    return nlohmann::json{{"key", key}, {"title", title}, {"items", std::move(items)}};
}

inline bool isLibraryKey(const std::string &k) {
    // "myfiles"/"recent_local": the HDD folder (UMP_LOCAL_MEDIA_DIR) — «На HDD» is one of the two sources
    // since 2026-10-23 (docs/26-wanted-hdd.md), and the films «Желаемое» downloads land there.
    static const std::set<std::string> kLib = {"jellyfin", "emby", "plex", "xtream", "webdav", "audiobookshelf",
                                              "subsonic", "ytmusic", "music", "podcasts", "dlna",
                                              "myfiles", "recent_local"};
    return kLib.count(k) > 0;
}

}  // namespace feed_detail

// The shelves for one viewer on one day. `titles` = the snapshot's (already parental-filtered) titles,
// `staticRows` = the snapshot's homeRows (library shelves, «Новинки недели» and the IMDb charts are
// taken from there), `exclude` = every id with a history entry or dismissal for this viewer.
inline nlohmann::json composeHomeRows(const nlohmann::json &titles, const nlohmann::json &staticRows,
                                      const std::set<std::string> &exclude, uint64_t seed,
                                      const HomeFeedExtras &extras = HomeFeedExtras{}) {
    using namespace feed_detail;
    const std::vector<FeedTitle> all = feedTitles(titles);
    std::set<std::string> seenIds, seenTconsts;
    std::vector<const FeedTitle *> pool;
    auto excluded = [&](const FeedTitle &t) {
        if (exclude.count(t.id) > 0) return true;
        if (!t.tconst.empty() && extras.excludeTconsts.count(t.tconst) > 0) return true;
        return false;
    };
    for (const FeedTitle &t : all) {
        seenIds.insert(t.id);
        if (!t.tconst.empty()) seenTconsts.insert(t.tconst);
        if (!excluded(t)) pool.push_back(&t);
    }
    // Add playable series_index candidates that are neither in the snapshot nor already watched/dismissed.
    for (const FeedTitle &t : extras.extraCandidates) {
        if (seenIds.count(t.id) > 0) continue;
        if (!t.tconst.empty() && seenTconsts.count(t.tconst) > 0) continue;
        if (excluded(t)) continue;
        seenIds.insert(t.id);
        if (!t.tconst.empty()) seenTconsts.insert(t.tconst);
        pool.push_back(&t);
    }
    const size_t kMinRow = 6;

    // Too small to compose anything: the static shelves, minus what the viewer has seen — and, outside
    // the library shelves, minus the audio titles (the snapshot's own «Сейчас доступно» lists them too).
    if (pool.size() < 12) {
        std::set<std::string> audio;
        if (titles.is_object())
            for (const auto &[id, t] : titles.items())
                if (t.is_object() && isAudioSource(t.value("source", std::string()))) audio.insert(id);
        nlohmann::json out = nlohmann::json::array();
        if (staticRows.is_array())
            for (const auto &r : staticRows) {
                if (!r.is_object()) continue;
                const std::string key = r.value("key", std::string());
                const bool lib = isLibraryKey(key);
                nlohmann::json items = nlohmann::json::array();
                if (r.contains("items") && r["items"].is_array())
                    for (const auto &it : r["items"]) {
                        if (!it.is_string()) continue;
                        const std::string id = it.get<std::string>();
                        if (!exclude.count(id) && (lib || !audio.count(id))) items.push_back(it);
                    }
                if (!items.empty()) out.push_back(row(key, r.value("title", std::string()), items));
            }
        return out;
    }

    const bool useTaste = extras.hasTaste && static_cast<bool>(extras.tasteBonus);
    auto tasteOf = [&](const FeedTitle &t) -> double {
        if (!useTaste) return 0.0;
        return std::clamp(extras.tasteBonus(t), -1.0, 1.0);
    };
    auto tasteWeightMult = [&](const FeedTitle &t, double posStrength) -> double {
        if (!useTaste) return 1.0;
        const double tb = tasteOf(t);
        if (tb >= 0.0) return 1.0 + posStrength * tb;
        return std::max(0.25, 1.0 + 0.75 * tb);   // softly demote disliked taste, never zero out
    };
    auto recordPlaced = [&](const nlohmann::json &items) {
        if (!extras.usedOut) return;
        for (const auto &x : items) if (x.is_string()) extras.usedOut->insert(x.get<std::string>());
    };

    FeedRng rng(seed);
    std::set<std::string> used = extras.alreadyUsed;
    nlohmann::json out = nlohmann::json::array();
    std::map<std::string, const nlohmann::json *> staticByKey;
    if (staticRows.is_array())
        for (const auto &r : staticRows) if (r.is_object()) staticByKey[r.value("key", std::string())] = &r;

    // 1. Library shelves first, untouched.
    if (staticRows.is_array())
        for (const auto &r : staticRows)
            if (r.is_object() && isLibraryKey(r.value("key", std::string()))) out.push_back(r);

    // «Новинки недели» is reserved FIRST (what arrived this week is shown there and nowhere else),
    // though it is placed after the two headline shelves.
    nlohmann::json newRow;
    if (auto it = staticByKey.find("newweek"); it != staticByKey.end()) {
        std::set<std::string> playable;
        for (const FeedTitle &t : all) playable.insert(t.id);
        nlohmann::json items = nlohmann::json::array();
        const nlohmann::json &r = *it->second;
        if (r.contains("items") && r["items"].is_array())
            for (const auto &x : r["items"]) {
                if (!x.is_string()) continue;
                const std::string id = x.get<std::string>();
                if (exclude.count(id) || !playable.count(id)) continue;
                if (titles.contains(id) && titles[id].is_object()) {
                    const std::string tc = titles[id].value("imdbId", std::string());
                    if (!tc.empty() && extras.excludeTconsts.count(tc)) continue;
                }
                items.push_back(x); used.insert(id);
            }
        if (!items.empty()) newRow = row("newweek", r.value("title", std::string("Новинки недели")), items);
    }

    // 2. «Выбор дня»: best quality gently tilted toward the viewer's taste, daily draw behind 4 anchors.
    {
        auto sc = [&](const FeedTitle &t) {
            if (!useTaste) return t.imdb + std::log10(t.votes + 10.0) * 0.05;
            return bayesRating(t) + std::log10(t.votes + 10.0) * 0.06 + 1.6 * tasteOf(t);
        };
        auto wt = [&](const FeedTitle &t) { return ratingWeight(t) * tasteWeightMult(t, 0.9); };
        nlohmann::json items = pickEx(pool, 24, 4, sc, true, wt, true, used, rng, /*maxExternal=*/6, /*maxAnchorExternal=*/1);
        if (items.size() >= kMinRow) { recordPlaced(items); out.push_back(row("available", "Выбор дня", items)); }
    }

    // 3. «Популярное у вас»: crowd-pleasers by votes blended with rating + gentle taste nudge.
    {
        auto sc = [&](const FeedTitle &t) { return popScore(t) + (useTaste ? 1.8 * tasteOf(t) : 0.0); };
        auto wt = [&](const FeedTitle &t) { const double p = popScore(t); return p * p * tasteWeightMult(t, 0.7); };
        nlohmann::json items = pickEx(pool, 20, 4, sc, true, wt, true, used, rng, /*maxExternal=*/5, /*maxAnchorExternal=*/1);
        if (items.size() >= kMinRow) { recordPlaced(items); out.push_back(row("popular", "Популярное у вас", items)); }
    }

    // 4. «Новинки недели».
    if (!newRow.is_null()) out.push_back(newRow);

    // 5. The discovery shelves, in a daily order.
    std::vector<nlohmann::json> discovery;
    // «Наугад»: plain random pick (rating 6+ so it stays watchable) — preserved for pure serendipity.
    {
        std::vector<const FeedTitle *> c;
        for (const FeedTitle *t : pool) if (t->imdb >= 6.0) c.push_back(t);
        auto noSc = [](const FeedTitle &) { return 0.0; };
        auto noWt = [](const FeedTitle &) { return 1.0; };
        nlohmann::json items = pickEx(c, 16, 0, noSc, false, noWt, false, used, rng, /*maxExternal=*/4);
        if (items.size() >= kMinRow) { recordPlaced(items); discovery.push_back(row("random", "Наугад", items)); }
    }

    // Three genres of the day:
    //   * Unpersonalized: biggest genre + 2 seeded random from eligible.
    //   * Personalized (balanced): 1 rotated favorite genre + 1 weighted favorite genre + 1 exploratory
    //     non-disliked genre so taste shines without creating a filter bubble.
    {
        std::map<std::string, std::vector<const FeedTitle *>> byGenre;
        for (const FeedTitle *t : pool) for (const auto &g : t->genres) byGenre[g].push_back(t);
        std::vector<std::pair<size_t, std::string>> eligible;
        for (const auto &[g, v] : byGenre) if (v.size() >= 8) eligible.emplace_back(v.size(), g);
        std::sort(eligible.begin(), eligible.end(), [](const auto &a, const auto &b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });

        std::vector<std::string> chosen;
        if (!useTaste || extras.genreAffinity.empty()) {
            if (!eligible.empty()) chosen.push_back(eligible[0].second);
            std::vector<std::string> rest;
            for (size_t i = 1; i < eligible.size(); ++i) rest.push_back(eligible[i].second);
            for (size_t i = rest.size(); i > 1; --i) std::swap(rest[i - 1], rest[rng.below(i)]);
            for (size_t i = 0; i < rest.size() && chosen.size() < 3; ++i) chosen.push_back(rest[i]);
        } else {
            auto affOf = [&](const std::string &g) -> double {
                auto it = extras.genreAffinity.find(g);
                return it == extras.genreAffinity.end() ? 0.0 : it->second;
            };
            std::vector<std::pair<double, std::string>> favs;
            std::vector<std::string> explore;
            for (const auto &[cnt, g] : eligible) {
                (void)cnt;
                const double a = affOf(g);
                if (a > 0.08) favs.emplace_back(a, g);
                else if (a >= -0.15) explore.push_back(g);
            }
            std::sort(favs.begin(), favs.end(), [](const auto &a, const auto &b) {
                return a.first != b.first ? a.first > b.first : a.second < b.second;
            });
            std::set<std::string> picked;
            // Slot 1: rotate daily among the viewer's top 3 favorite genres.
            if (!favs.empty()) {
                const size_t topK = std::min<size_t>(3, favs.size());
                const std::string &g = favs[rng.below(topK)].second;
                chosen.push_back(g); picked.insert(g);
            }
            // Slot 2: weighted draw among remaining favorite genres.
            {
                std::vector<std::pair<double, std::string>> rem;
                double total = 0.0;
                for (const auto &p : favs) if (!picked.count(p.second)) { rem.push_back(p); total += p.first; }
                if (!rem.empty() && total > 0.0) {
                    double r = rng.uniform() * total;
                    size_t k = 0;
                    for (; k + 1 < rem.size(); ++k) { r -= rem[k].first; if (r < 0) break; }
                    chosen.push_back(rem[k].second); picked.insert(rem[k].second);
                }
            }
            // Slot 3: exploratory genre (serendipity) from remaining non-disliked genres.
            {
                std::vector<std::string> expPool;
                for (const auto &g : explore) if (!picked.count(g)) expPool.push_back(g);
                if (expPool.empty())
                    for (const auto &[cnt, g] : eligible) { (void)cnt; if (!picked.count(g)) expPool.push_back(g); }
                for (size_t i = expPool.size(); i > 1; --i) std::swap(expPool[i - 1], expPool[rng.below(i)]);
                for (const auto &g : expPool) {
                    if (chosen.size() >= 3) break;
                    chosen.push_back(g); picked.insert(g);
                }
            }
        }
        auto sc = [&](const FeedTitle &t) { return (useTaste ? bayesRating(t) + 1.2 * tasteOf(t) : t.imdb); };
        auto wt = [&](const FeedTitle &t) { return ratingWeight(t) * tasteWeightMult(t, 0.7); };
        for (const std::string &g : chosen) {
            nlohmann::json items = pickEx(byGenre[g], 16, 2, sc, true, wt, true, used, rng, /*maxExternal=*/4, /*maxAnchorExternal=*/1);
            if (items.size() >= kMinRow) { recordPlaced(items); discovery.push_back(row("genre_" + g, "Сегодня в жанре: " + g, items)); }
        }
    }

    // A decade of the day (gently weighted toward viewer's liked eras when taste is known).
    {
        std::map<int, std::vector<const FeedTitle *>> byDecade;
        for (const FeedTitle *t : pool) if (t->year >= 1900) byDecade[(t->year / 10) * 10].push_back(t);
        std::vector<int> eligible;
        for (const auto &[d, v] : byDecade) if (v.size() >= 10) eligible.push_back(d);
        if (!eligible.empty()) {
            int d = eligible[0];
            if (!useTaste || extras.decadeAffinity.empty()) {
                d = eligible[rng.below(eligible.size())];
            } else {
                double total = 0.0;
                std::vector<double> wts;
                for (int dec : eligible) {
                    auto it = extras.decadeAffinity.find(dec);
                    const double a = (it == extras.decadeAffinity.end()) ? 0.0 : it->second;
                    const double w = std::max(0.3, 1.0 + 2.2 * a);
                    wts.push_back(w);
                    total += w;
                }
                double r = rng.uniform() * total;
                size_t k = 0;
                for (; k + 1 < eligible.size(); ++k) { r -= wts[k]; if (r < 0) break; }
                d = eligible[k];
            }
            auto sc = [&](const FeedTitle &t) { return (useTaste ? bayesRating(t) + 1.0 * tasteOf(t) : t.imdb); };
            auto wt = [&](const FeedTitle &t) { return ratingWeight(t) * tasteWeightMult(t, 0.7); };
            nlohmann::json items = pickEx(byDecade[d], 16, 2, sc, true, wt, true, used, rng, /*maxExternal=*/4, /*maxAnchorExternal=*/1);
            if (items.size() >= kMinRow) { recordPlaced(items); discovery.push_back(row("decade_" + std::to_string(d), "Из " + std::to_string(d) + "-х", items)); }
        }
    }

    // Well rated, little known.
    {
        std::vector<const FeedTitle *> c;
        for (const FeedTitle *t : pool) if (t->imdb >= 7.3 && t->votes > 0 && t->votes < 60000) c.push_back(t);
        auto sc = [&](const FeedTitle &t) { return (useTaste ? bayesRating(t) + 1.2 * tasteOf(t) : t.imdb); };
        auto wt = [&](const FeedTitle &t) { return ratingWeight(t) * tasteWeightMult(t, 0.7); };
        nlohmann::json items = pickEx(c, 16, 2, sc, true, wt, true, used, rng, /*maxExternal=*/5, /*maxAnchorExternal=*/1);
        if (items.size() >= kMinRow) { recordPlaced(items); discovery.push_back(row("gems", "Незаслуженно малоизвестное", items)); }
    }

    // Series not yet started — draws freely across both catalog series and playable series_index series!
    {
        std::vector<const FeedTitle *> c;
        for (const FeedTitle *t : pool) if (t->type == "series") c.push_back(t);
        auto sc = [&](const FeedTitle &t) { return (useTaste ? bayesRating(t) + 2.0 * tasteOf(t) : bayesRating(t)); };
        auto wt = [&](const FeedTitle &t) { return ratingWeight(t) * tasteWeightMult(t, 1.1); };
        const size_t cap = extras.extraCandidates.empty() ? 16 : 20;
        nlohmann::json items = pickEx(c, cap, 2, sc, true, wt, true, used, rng);
        if (items.size() >= kMinRow) { recordPlaced(items); discovery.push_back(row("series_fresh", "Сериалы, которые вы ещё не начинали", items)); }
    }

    // The IMDb charts: first six as the chart has them, the rest in a daily order. A chart is a list
    // people know, so it is the one kind of shelf allowed to repeat a title the headline shelves hold
    // (its titles are still marked used, so nothing AFTER it repeats them).
    for (const char *key : {"imdb_top_movies", "imdb_top_series", "imdb_popular"}) {
        auto it = staticByKey.find(key);
        if (it == staticByKey.end()) continue;
        const nlohmann::json &r = *it->second;
        if (!r.contains("items") || !r["items"].is_array()) continue;
        std::vector<std::string> ids;
        for (const auto &x : r["items"]) {
            if (!x.is_string()) continue;
            const std::string id = x.get<std::string>();
            if (exclude.count(id)) continue;
            if (titles.contains(id) && titles[id].is_object()) {
                const std::string tc = titles[id].value("imdbId", std::string());
                if (!tc.empty() && extras.excludeTconsts.count(tc)) continue;
            }
            ids.push_back(id);
        }
        nlohmann::json items = nlohmann::json::array();
        size_t i = 0;
        for (; i < ids.size() && i < 6; ++i) items.push_back(ids[i]);
        std::vector<std::string> rest(ids.begin() + static_cast<long>(i), ids.end());
        for (size_t k = rest.size(); k > 1; --k) std::swap(rest[k - 1], rest[rng.below(k)]);
        for (const auto &id : rest) { if (items.size() >= 24) break; items.push_back(id); }
        for (const auto &x : items) used.insert(x.get<std::string>());
        if (items.size() >= kMinRow) discovery.push_back(row(key, r.value("title", std::string(key)), items));
    }

    for (size_t i = discovery.size(); i > 1; --i) std::swap(discovery[i - 1], discovery[rng.below(i)]);
    for (auto &r : discovery) out.push_back(std::move(r));
    return out;
}

}  // namespace umpgw
