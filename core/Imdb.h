#pragma once
// IMDb ratings + chart data, loaded from the compact artifacts produced by tools/build_imdb.py
// out of IMDb's official non-commercial datasets. Qt-independent (plain std C++ + nlohmann), so it
// links into the headless gateway and unit tests exactly like Catalog/ProgressStore do.
//
//   data/imdb_index.json   {"<normKey>|<year>": {"r":rating,"v":votes,"t":tconst}, ...}
//   data/imdb_charts.json  {"charts":[{"key","title","items":[{tconst,title,orig,year,rating,...}]}]}
//
// The gateway uses lookup() to put a real IMDb rating on every umedia title it can match, and
// charts() to build the "discovery" Home rows (IMDb Top / Popular).
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ump {

struct ImdbRating {
    double      rating = 0.0;
    int         votes  = 0;
    std::string tconst;
};

struct ImdbChartItem {
    std::string tconst;
    std::string title;                  // display title (Russian when the dataset has a RU aka)
    std::string orig;                   // original-language title (Latin for Hollywood) — search key
    int         year   = 0;
    double      rating = 0.0;
    int         votes  = 0;
    std::string type;                   // "movie" | "series"
    std::vector<std::string> genres;
};

struct ImdbChart {
    std::string key;
    std::string title;
    std::vector<ImdbChartItem> items;
};

class ImdbData {
public:
    bool loadIndex(const std::string &path);    // data/imdb_index.json
    bool loadCharts(const std::string &path);   // data/imdb_charts.json
    bool indexLoaded()  const { return m_indexLoaded; }
    bool chartsLoaded() const { return !m_charts.empty(); }

    // Real IMDb rating for a title. Matches both the localized title and the original-language
    // title, at the given year and +/-1 (sources disagree by a year for late-December/festival
    // releases). nullopt when nothing matches → the caller leaves the rating at 0 and the UI hides
    // the badge. Year <= 0 (unknown) never matches: the index is keyed by real release years.
    std::optional<ImdbRating> lookup(const std::string &title,
                                     const std::string &origTitle, int year) const;

    // Exact rating for a known IMDb id (a local .nfo carries the tconst, so we can skip the fuzzy
    // title+year match entirely). nullopt when the id isn't in our dataset.
    std::optional<ImdbRating> ratingByTconst(const std::string &tconst) const;

    const std::vector<ImdbChart> &charts() const { return m_charts; }

    // Byte-level title normalization. MUST stay identical to tools/build_imdb.py::normKey so the
    // C++ lookup keys match the Python-built index byte-for-byte without a shared Unicode library:
    //   ASCII A-Z -> lowercase ; ASCII 0-9 kept ; byte >= 0x80 kept verbatim ; else dropped.
    // Cyrillic is thus matched case-sensitively (fine: both sides use Title Case and the year
    // disambiguates); Latin original titles fold fully.
    static std::string normKey(const std::string &s);

private:
    std::optional<ImdbRating> at(const std::string &normName, int year) const;

    // The index, compact (perf 03.11.2026): ~80k "normKey|year" entries were two hash maps of std::string
    // keys and ImdbRating values, ~22 MB of the gateway's memory; now one arena of the key and tconst bytes,
    // a 32-byte entry each and two open-addressing tables of entry numbers (~7 MB). Same answers.
    // Then (G8, same day): 24-byte entries, and a tconst's bytes kept once for the consecutive keys of one
    // title (its English, original and Russian names) — ~6 MB.
#pragma pack(push, 4)
    struct Entry { uint32_t keyOff = 0, tcOff = 0; uint16_t keyLen = 0, tcLen = 0; int votes = 0; double rating = 0.0; };
#pragma pack(pop)
    std::string m_arena;
    std::vector<Entry> m_entries;
    std::vector<uint32_t> m_byKey;      // "normKey|year" -> entry + 1 (0 = empty slot), size a power of two
    std::vector<uint32_t> m_byTconst;   // tconst -> entry + 1: per tconst the entry with the smallest key
    std::vector<ImdbChart> m_charts;
    bool m_indexLoaded = false;
};

} // namespace ump
