#include "CatalogOps.h"

#include "Imdb.h"   // ImdbData::normKey — the same byte-level title fold used everywhere else

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace ump {

int offerQualityTier(const std::string &quality) {
    std::string q;
    for (unsigned char c : quality) q.push_back(static_cast<char>(std::tolower(c)));
    auto has = [&](const char *s) { return q.find(s) != std::string::npos; };
    if (has("2160") || has("4k") || has("uhd")) return 4;
    if (has("1080")) return 3;
    if (has("720"))  return 2;
    if (has("480") || has("360") || has("sd")) return 1;
    // "direct" / "" / anything unlabeled = original-quality stream → treat as good (never demote below SD).
    return 3;
}

namespace {

std::string asciiLower(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool icontains(const std::string &hay, const std::string &needle) {
    return asciiLower(hay).find(asciiLower(needle)) != std::string::npos;
}

} // namespace

bool TitleFilter::matches(const Title &t) const {
    if (yearMin > 0 || yearMax > 0) {
        if (t.year <= 0) return false;                       // unknown year can't be confirmed in range
        if (yearMin > 0 && t.year < yearMin) return false;
        if (yearMax > 0 && t.year > yearMax) return false;
    }
    if (minRating > 0.0 && t.imdb < minRating) return false;
    if (!type.empty() && t.type != type) return false;
    if (!source.empty() && t.source != source) return false;
    if (!genre.empty()) {
        bool hit = false;
        for (const auto &g : t.genres)
            if (icontains(g, genre)) { hit = true; break; }
        if (!hit) return false;
    }
    return true;
}

std::vector<Title> filterTitles(const std::vector<Title> &in, const TitleFilter &f) {
    std::vector<Title> out;
    out.reserve(in.size());
    for (const auto &t : in)
        if (f.matches(t)) out.push_back(t);
    return out;
}

namespace {

// A small whitelist of ACTUAL roman numerals (sequel range i..xx). A "letters are all in {i,v,x,l,c,d,m}"
// check wrongly matches real English words ("mix", "civil", "did", "dim", "mill"), which would silently
// mis-group unrelated films — so we match only valid numerals, keeping the heuristic precise.
bool isRoman(const std::string &w) {
    static const std::set<std::string> kRomans = {
        "i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x",
        "xi", "xii", "xiii", "xiv", "xv", "xvi", "xvii", "xviii", "xix", "xx",
    };
    return kRomans.count(w) > 0;
}
bool isDigits(const std::string &w) {
    return !w.empty() && std::all_of(w.begin(), w.end(), [](unsigned char c) { return std::isdigit(c); });
}

} // namespace

std::string collectionKey(const std::string &title) {
    std::string s = asciiLower(title);
    // & -> and (so "X & Y" folds like the search normalizer)
    { std::string r; for (size_t i = 0; i < s.size(); ++i) { if (s[i] == '&') r += "and"; else r += s[i]; } s = r; }
    // Subtitle: keep only the part before the first ':'.
    if (auto c = s.find(':'); c != std::string::npos) s = s.substr(0, c);
    // Tokenize on non-alphanumeric.
    std::vector<std::string> w;
    { std::string cur; for (unsigned char c : s) { if (std::isalnum(c)) cur += static_cast<char>(c); else if (!cur.empty()) { w.push_back(cur); cur.clear(); } } if (!cur.empty()) w.push_back(cur); }
    // Strip a trailing sequel marker: a number / roman numeral, and a preceding "part"/"chapter"/"vol".
    if (!w.empty() && (isDigits(w.back()) || isRoman(w.back()))) {
        w.pop_back();
        if (!w.empty() && (w.back() == "part" || w.back() == "chapter" || w.back() == "vol" || w.back() == "volume"))
            w.pop_back();
    }
    // Drop a leading article so "the x" and "x" share a franchise.
    if (w.size() > 1 && (w.front() == "the" || w.front() == "a" || w.front() == "an")) w.erase(w.begin());
    std::string key;
    for (const auto &t : w) { if (!key.empty()) key += ' '; key += t; }
    return key;
}

std::vector<CollectionGroup> groupCollections(const std::vector<TitleRef> &titles) {
    struct Acc { std::vector<std::string> ids; std::string name; };
    std::map<std::string, Acc> groups;
    std::vector<std::string> order;
    for (const auto &t : titles) {
        if (t.title.empty()) continue;
        const std::string key = collectionKey(t.title);
        if (key.empty()) continue;
        Acc &a = groups[key];
        if (a.ids.empty()) order.push_back(key);
        a.ids.push_back(t.id);
        if (a.name.empty() || t.title.size() < a.name.size()) a.name = t.title;   // shortest ≈ base entry
    }
    std::vector<CollectionGroup> out;
    for (const auto &key : order) {
        const Acc &a = groups[key];
        if (a.ids.size() >= 2) out.push_back(CollectionGroup{key, a.name, a.ids});
    }
    return out;
}

namespace {

// Mirrors server/main.cpp's splitCsv (comma-separated, trims spaces/tabs, drops empties) so the
// genre union here matches exactly how the crawl later re-splits "genres" for display.
std::vector<std::string> splitCsvTrim(const std::string &s) {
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

} // namespace

void mergeSeriesIdxFields(SeriesIdxFields &existing, const SeriesIdxFields &incoming) {
    if (existing.origTitle.empty()) existing.origTitle = incoming.origTitle;
    if (existing.year == 0)         existing.year      = incoming.year;
    if (existing.poster.empty())    existing.poster    = incoming.poster;
    if (existing.country.empty())   existing.country   = incoming.country;
    if (existing.genresCsv.empty()) {
        existing.genresCsv = incoming.genresCsv;
    } else if (!incoming.genresCsv.empty()) {
        auto have = splitCsvTrim(existing.genresCsv);
        for (const auto &g : splitCsvTrim(incoming.genresCsv))
            if (std::find(have.begin(), have.end(), g) == have.end()) {
                existing.genresCsv += ", " + g;
                have.push_back(g);
            }
    }
}

std::vector<DupGroup> findDuplicates(const std::vector<TitleRef> &titles) {
    struct Acc {
        std::vector<std::string> ids;
        std::vector<std::string> sources;   // kept distinct, insertion order
    };
    std::map<std::string, Acc> groups;
    std::vector<std::string> order;          // stable output order = first-seen key

    for (const auto &t : titles) {
        if (t.title.empty()) continue;
        const std::string key = ImdbData::normKey(t.title) + "|" + std::to_string(t.year) + "|" + t.type;
        Acc &a = groups[key];
        if (a.ids.empty()) order.push_back(key);
        a.ids.push_back(t.id);
        if (!t.source.empty() &&
            std::find(a.sources.begin(), a.sources.end(), t.source) == a.sources.end())
            a.sources.push_back(t.source);
    }

    std::vector<DupGroup> out;
    for (const auto &key : order) {
        const Acc &a = groups[key];
        if (a.sources.size() >= 2) out.push_back(DupGroup{key, a.ids, a.sources});
    }
    return out;
}

} // namespace ump
