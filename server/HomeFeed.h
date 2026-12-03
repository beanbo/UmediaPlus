#pragma once
// THE HOME FEED, COMPOSED PER DAY. The catalog snapshot carries static shelves — "Сейчас доступно",
// "Популярное у вас", the IMDb charts, ten genre charts, five "<genre> · доступно" rows — every one of
// them the same best-first list on every visit, and the same titles in most of them: measured on the
// live catalog, 21 shelves showed 281 distinct titles, 46 of them four or more times, the top three in
// NINE shelves each («Властелин колец», «Бойцовский клуб»...). The user's words: «там всё время одно и
// то же».
//
// This composes the shelves at SERVE time from the snapshot's titles instead:
//   * a seed per (profile, calendar day): the feed is stable while you browse tonight and different
//     tomorrow — reshuffling on every return to Home would move the card you were about to open;
//   * what the viewer has already touched (any history entry) is left out of discovery shelves — it is
//     on «Продолжить» already, and a finished film is not a discovery;
//   * each shelf keeps a few best-first ANCHORS and fills the rest by weighted random sampling from a
//     larger pool (rating-weighted, so the sample is still good), and a title is placed in ONE shelf per
//     day — the whole catalog gets a turn, in a different place each day;
//   * the ten static genre charts and the five "· доступно" genre rows give way to three "Сегодня в
//     жанре" shelves (one for the biggest genre, two drawn by the day), a decade of the day, a shelf of
//     well-rated titles with few votes, the series not yet started, and a plain random pick — the
//     "рандом" that was asked for, in so many words.
// Library shelves (Jellyfin, Plex, music...) and «Новинки недели» pass through untouched; the IMDb
// chart shelves keep their first six and shuffle the rest. Shelf shape is unchanged — {key, title,
// items} — so no client needs to change for this.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <ctime>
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

// Genre names arrive in two languages: IMDb's English and umedia's lower-case Russian. One label.
inline std::string genreLabel(const std::string &raw) {
    static const std::map<std::string, std::string> kMap = {
        {"drama", "Драма"}, {"драма", "Драма"}, {"adventure", "Приключения"}, {"приключения", "Приключения"},
        {"action", "Боевик"}, {"боевик", "Боевик"}, {"crime", "Криминал"}, {"криминал", "Криминал"},
        {"comedy", "Комедия"}, {"комедия", "Комедия"}, {"юмор", "Комедия"}, {"thriller", "Триллер"}, {"триллер", "Триллер"},
        {"animation", "Мультфильм"}, {"мультфильм", "Мультфильм"}, {"fantasy", "Фэнтези"}, {"фэнтези", "Фэнтези"},
        {"sci-fi", "Фантастика"}, {"science fiction", "Фантастика"}, {"фантастика", "Фантастика"},
        {"horror", "Ужасы"}, {"ужасы", "Ужасы"}, {"mystery", "Детектив"}, {"детектив", "Детектив"},
        {"romance", "Мелодрама"}, {"мелодрама", "Мелодрама"}, {"family", "Семейный"}, {"семейный", "Семейный"},
        {"biography", "Биография"}, {"биография", "Биография"}, {"history", "История"}, {"история", "История"},
        {"war", "Военный"}, {"военный", "Военный"}, {"documentary", "Документальный"}, {"документальный", "Документальный"},
        {"musical", "Мюзикл"}, {"мюзикл", "Мюзикл"}, {"music", "Музыка"}, {"музыка", "Музыка"},
        {"western", "Вестерн"}, {"вестерн", "Вестерн"}, {"sport", "Спорт"}, {"спорт", "Спорт"},
        {"реальное тв", "Реальное ТВ"}, {"reality-tv", "Реальное ТВ"},
    };
    std::string low;
    for (unsigned char c : raw) low += (c < 0x80) ? static_cast<char>(std::tolower(c)) : static_cast<char>(c);
    if (auto it = kMap.find(low); it != kMap.end()) return it->second;
    return raw;   // an unknown name is shown as it came
}

struct FeedTitle {
    std::string id, type;
    double imdb = 0.0, votes = 0.0;
    int year = 0;
    std::vector<std::string> genres;   // normalised labels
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
        if (t.contains("genres") && t["genres"].is_array()) {
            std::set<std::string> seen;
            for (const auto &g : t["genres"])
                if (g.is_string()) { const std::string l = genreLabel(g.get<std::string>()); if (!l.empty() && seen.insert(l).second) ft.genres.push_back(l); }
        }
        out.push_back(std::move(ft));
    }
    std::sort(out.begin(), out.end(), [](const FeedTitle &a, const FeedTitle &b) { return a.id < b.id; });   // order-independent input
    return out;
}

namespace feed_detail {

inline double popScore(const FeedTitle &t) { return std::log10(t.votes + 10.0) * 2.0 + t.imdb; }
inline double ratingWeight(const FeedTitle &t) { const double r = std::max(0.0, t.imdb - 4.0); return 0.2 + r * r; }

// Up to `count` ids: the first `anchors` best (by `score`) in order, then a weighted draw without
// replacement from the rest (`weight`). Everything placed goes into `used`, and nothing in `used` is
// placed again — one shelf per title per day.
inline nlohmann::json pick(std::vector<const FeedTitle *> cands, size_t count, size_t anchors,
                           double (*score)(const FeedTitle &), double (*weight)(const FeedTitle &),
                           std::set<std::string> &used, FeedRng &rng) {
    nlohmann::json items = nlohmann::json::array();
    cands.erase(std::remove_if(cands.begin(), cands.end(), [&](const FeedTitle *t) { return used.count(t->id) > 0; }), cands.end());
    if (score) std::stable_sort(cands.begin(), cands.end(), [&](const FeedTitle *a, const FeedTitle *b) { return score(*a) > score(*b); });
    size_t i = 0;
    for (; i < cands.size() && items.size() < anchors && items.size() < count; ++i) {
        items.push_back(cands[i]->id); used.insert(cands[i]->id);
    }
    std::vector<const FeedTitle *> rest(cands.begin() + static_cast<long>(i), cands.end());
    while (!rest.empty() && items.size() < count) {
        double total = 0.0;
        for (const FeedTitle *t : rest) total += weight ? weight(*t) : 1.0;
        double r = rng.uniform() * total;
        size_t k = 0;
        for (; k + 1 < rest.size(); ++k) { r -= weight ? weight(*rest[k]) : 1.0; if (r < 0) break; }
        items.push_back(rest[k]->id); used.insert(rest[k]->id);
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
// taken from there), `exclude` = every id with a history entry for this viewer.
inline nlohmann::json composeHomeRows(const nlohmann::json &titles, const nlohmann::json &staticRows,
                                      const std::set<std::string> &exclude, uint64_t seed) {
    using namespace feed_detail;
    const std::vector<FeedTitle> all = feedTitles(titles);
    std::vector<const FeedTitle *> pool;
    for (const FeedTitle &t : all) if (!exclude.count(t.id)) pool.push_back(&t);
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

    FeedRng rng(seed);
    std::set<std::string> used;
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
                items.push_back(x); used.insert(id);
            }
        if (!items.empty()) newRow = row("newweek", r.value("title", std::string("Новинки недели")), items);
    }
    // 2. «Выбор дня»: the best, with a daily draw behind four anchors.
    {
        nlohmann::json items = pick(pool, 24, 4, [](const FeedTitle &t) { return t.imdb + std::log10(t.votes + 10.0) * 0.05; }, ratingWeight, used, rng);
        if (items.size() >= kMinRow) out.push_back(row("available", "Выбор дня", items));
    }
    // 3. «Популярное у вас»: crowd-pleasers by votes blended with rating.
    {
        nlohmann::json items = pick(pool, 20, 4, popScore, [](const FeedTitle &t) { const double p = popScore(t); return p * p; }, used, rng);
        if (items.size() >= kMinRow) out.push_back(row("popular", "Популярное у вас", items));
    }
    // 4. «Новинки недели».
    if (!newRow.is_null()) out.push_back(newRow);

    // 5. The discovery shelves, in a daily order.
    std::vector<nlohmann::json> discovery;
    // «Наугад»: the plain random pick (rating 6+ so it stays watchable).
    {
        std::vector<const FeedTitle *> c;
        for (const FeedTitle *t : pool) if (t->imdb >= 6.0) c.push_back(t);
        nlohmann::json items = pick(c, 16, 0, nullptr, nullptr, used, rng);
        if (items.size() >= kMinRow) discovery.push_back(row("random", "Наугад", items));
    }
    // Three genres of the day: the biggest genre, plus two drawn from the rest with enough titles.
    {
        std::map<std::string, std::vector<const FeedTitle *>> byGenre;
        for (const FeedTitle *t : pool) for (const auto &g : t->genres) byGenre[g].push_back(t);
        std::vector<std::pair<size_t, std::string>> eligible;
        for (const auto &[g, v] : byGenre) if (v.size() >= 8) eligible.emplace_back(v.size(), g);
        std::sort(eligible.begin(), eligible.end(), [](const auto &a, const auto &b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        std::vector<std::string> chosen;
        if (!eligible.empty()) chosen.push_back(eligible[0].second);
        std::vector<std::string> rest;
        for (size_t i = 1; i < eligible.size(); ++i) rest.push_back(eligible[i].second);
        for (size_t i = rest.size(); i > 1; --i) std::swap(rest[i - 1], rest[rng.below(i)]);   // Fisher–Yates, seeded
        for (size_t i = 0; i < rest.size() && chosen.size() < 3; ++i) chosen.push_back(rest[i]);
        for (const std::string &g : chosen) {
            nlohmann::json items = pick(byGenre[g], 16, 2, [](const FeedTitle &t) { return t.imdb; }, ratingWeight, used, rng);
            if (items.size() >= kMinRow) discovery.push_back(row("genre_" + g, "Сегодня в жанре: " + g, items));
        }
    }
    // A decade of the day.
    {
        std::map<int, std::vector<const FeedTitle *>> byDecade;
        for (const FeedTitle *t : pool) if (t->year >= 1900) byDecade[(t->year / 10) * 10].push_back(t);
        std::vector<int> eligible;
        for (const auto &[d, v] : byDecade) if (v.size() >= 10) eligible.push_back(d);
        if (!eligible.empty()) {
            const int d = eligible[rng.below(eligible.size())];
            nlohmann::json items = pick(byDecade[d], 16, 2, [](const FeedTitle &t) { return t.imdb; }, ratingWeight, used, rng);
            if (items.size() >= kMinRow) discovery.push_back(row("decade_" + std::to_string(d), "Из " + std::to_string(d) + "-х", items));
        }
    }
    // Well rated, little known.
    {
        std::vector<const FeedTitle *> c;
        for (const FeedTitle *t : pool) if (t->imdb >= 7.3 && t->votes > 0 && t->votes < 60000) c.push_back(t);
        nlohmann::json items = pick(c, 16, 2, [](const FeedTitle &t) { return t.imdb; }, ratingWeight, used, rng);
        if (items.size() >= kMinRow) discovery.push_back(row("gems", "Незаслуженно малоизвестное", items));
    }
    // Series not yet started (anything with history is excluded from the pool already).
    {
        std::vector<const FeedTitle *> c;
        for (const FeedTitle *t : pool) if (t->type == "series") c.push_back(t);
        nlohmann::json items = pick(c, 16, 2, [](const FeedTitle &t) { return t.imdb; }, ratingWeight, used, rng);
        if (items.size() >= kMinRow) discovery.push_back(row("series_fresh", "Сериалы, которые вы ещё не начинали", items));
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
        for (const auto &x : r["items"]) if (x.is_string() && !exclude.count(x.get<std::string>())) ids.push_back(x.get<std::string>());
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
