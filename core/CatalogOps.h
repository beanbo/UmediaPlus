#pragma once
// Pure catalog operations — filtering and cross-source duplicate detection. No Qt / no I/O, so they
// unit-test cleanly and link into both the gateway and the tests. Operate on the domain Title plus a
// tiny TitleRef projection for dedup (the server already holds the richer JSON).
#include "domain.h"

#include <string>
#include <vector>

namespace ump {

// --- Advanced filtering -------------------------------------------------------------------------
// Every field is optional: a zero/empty field imposes no constraint. When ANY year bound is set, a
// title with an unknown year (0) is excluded (we can't confirm it falls in range).
struct TitleFilter {
    int         yearMin   = 0;     // inclusive; 0 = no lower bound
    int         yearMax   = 0;     // inclusive; 0 = no upper bound
    double      minRating = 0.0;   // IMDb rating >= this; 0 = any
    std::string genre;             // case-insensitive substring match against any genre; "" = any
    std::string source;            // exact match on Title::source; "" = any
    std::string type;              // "movie" | "series"; "" = any

    bool matches(const Title &t) const;
};
std::vector<Title> filterTitles(const std::vector<Title> &in, const TitleFilter &f);

// --- Cross-source duplicate detection -------------------------------------------------------------
// Minimal projection of a catalog title for dedup.
struct TitleRef {
    std::string id;
    std::string title;
    int         year = 0;
    std::string type;     // "movie" | "series"
    std::string source;   // umedia / jellyfin / local / torrserver / …
};
struct DupGroup {
    std::string              key;      // normalized "<normTitle>|<year>|<type>"
    std::vector<std::string> ids;      // catalog ids that collide (>= 2)
    std::vector<std::string> sources;  // distinct sources represented (>= 2)
};
// Group titles by normalized (title, year, type) and return only the groups that span >= 2 DISTINCT
// sources — i.e. the same film/show available from more than one place, a candidate for a merged card.
// A single source listing a title twice is NOT reported (that's the per-source catalog's own concern).
std::vector<DupGroup> findDuplicates(const std::vector<TitleRef> &titles);

// --- Franchise / collection grouping --------------------------------------------------------------
// A collection key folds a title to its franchise: the part before a ':' subtitle ("Spider-Man: NWH"
// -> "spider man"), or the title with a trailing sequel marker stripped (a number / roman numeral,
// optionally after "part"/"chapter"): "John Wick 3" / "John Wick: Chapter 2" -> "john wick". A precise
// (low-false-positive) heuristic — it deliberately does NOT group subtitle-word sequels like
// "The Matrix Reloaded" (no number/colon), which need real metadata to disambiguate from unrelated films.
std::string collectionKey(const std::string &title);

struct CollectionGroup {
    std::string key;                  // the franchise key (collectionKey)
    std::string name;                 // display name (the shortest title in the group ≈ the base entry)
    std::vector<std::string> ids;     // catalog ids in the franchise (>= 2), in input order
};
// Group titles by collectionKey; return only franchises with >= 2 entries.
std::vector<CollectionGroup> groupCollections(const std::vector<TitleRef> &titles);

// Quality tier of an offer's quality label, for ordering the offers of a merged canonical card so the
// best-resolution source plays by default (I15). Higher = better. CRUCIALLY, an unknown or "direct"
// label maps to a GOOD tier (a Jellyfin/Plex "direct" stream is the original file, not a low-res one),
// so a known-good source is never demoted below a labeled sub-1080p variant.
//   4K/2160p/UHD -> 4 ; 1080p -> 3 ; direct/"" /unknown -> 3 ; 720p -> 2 ; 480p -> 1 ; lower -> 1
int offerQualityTier(const std::string &quality);

// --- Series-index metadata merge (server's crawlSeriesIdx dedup-by-cat_id) -----------------------
// The umedia series index crawl visits the same cat_id from multiple genre/searchCat buckets (a
// series is cross-listed under several genres). Plain fields — no nlohmann::json here — so this
// stays Qt/json-free and unit-testable like the rest of CatalogOps.
struct SeriesIdxFields {
    std::string origTitle;
    int         year = 0;
    std::string poster;
    std::string genresCsv;    // comma-separated, source language
    std::string country;
};
// Folds `incoming` (a later bucket's view of the same cat_id) into `existing` (the first-seen one):
// scalar fields are backfilled only when `existing` is missing them (first-seen wins on conflict),
// genres are UNIONed (new tokens from `incoming` appended) since broader genre coverage is the whole
// point of crawling more buckets. Mutates `existing` in place.
void mergeSeriesIdxFields(SeriesIdxFields &existing, const SeriesIdxFields &incoming);

} // namespace ump
