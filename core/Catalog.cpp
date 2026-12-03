#include "Catalog.h"
#include "CatalogTree.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <sstream>

using nlohmann::json;

namespace ump {
namespace {

// Case-insensitive substring test (ASCII fold; multibyte UTF-8 bytes pass
// through unchanged, which is sufficient for the substring semantics we need).
std::string toLower(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool contains(const std::string &haystack, const std::string &needle) {
    return haystack.find(needle) != std::string::npos;
}

// Fold a title/query to a canonical form for fuzzy matching:
//   - ASCII lowercase ("&" -> "and"),
//   - punctuation -> spaces (so "spider-man" and "spider man" agree),
//   - whitespace collapsed + trimmed,
//   - a single leading English article (the/a/an) dropped ("The Matrix" == "matrix").
// UTF-8 (Cyrillic) bytes pass through untouched, so Russian titles still match; only ASCII case and
// punctuation are normalized. This keeps the search forgiving about articles, ampersands, hyphens,
// and word order without pulling in a Unicode dependency.
std::string normForSearch(const std::string &s) {
    std::string a;
    a.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '&') { a += " and "; ++i; continue; }   // spaces so "R&B" -> "r and b", not "randb"
        if (c < 0x80) {                                  // ASCII: fold case, punctuation -> space
            char lc = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : static_cast<char>(c);
            bool keep = (lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9');
            a.push_back(keep ? lc : ' ');
            ++i;
            continue;
        }
        // UTF-8 2-byte Cyrillic (U+0400–U+04FF): decode the codepoint, case-fold, re-encode — so a
        // lowercase query matches a Title-case title across the WHOLE block, not just Russian А-Я/Ё:
        // Ukrainian Є/І/Ї/Ґ, Belarusian Ў, Serbian Љ/Њ/Џ, and the extended pairs all fold. Matches what
        // the client's QString::toLower does. Any other multibyte sequence passes through verbatim.
        if (c >= 0xD0 && c <= 0xD3 && i + 1 < s.size()) {
            unsigned char d = static_cast<unsigned char>(s[i + 1]);
            if (d >= 0x80 && d <= 0xBF) {
                int cp = ((c & 0x1F) << 6) | (d & 0x3F);
                if      (cp >= 0x0400 && cp <= 0x040F) cp += 0x50;     // Ѐ–Џ  -> ѐ–џ
                else if (cp >= 0x0410 && cp <= 0x042F) cp += 0x20;     // А–Я  -> а–я
                else if (((cp >= 0x0460 && cp <= 0x0481) || (cp >= 0x048A && cp <= 0x04BF) ||
                          (cp >= 0x04D0 && cp <= 0x04FF)) && (cp & 1) == 0)
                    cp += 1;                                           // extended even(upper) -> +1(lower)
                // Typo tolerance: fold ё->е and drop the hard/soft signs (ъ/ь), which
                // users routinely omit or confuse ("сверхестественное" == "Сверхъестественное").
                if (cp == 0x0451) cp = 0x0435;                         // ё -> е
                if (cp == 0x044A || cp == 0x044C) { i += 2; continue; } // drop ъ / ь
                a.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                a.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                i += 2;
                continue;
            }
        }
        a.push_back(static_cast<char>(c));
        ++i;
    }
    // collapse runs of spaces, trim
    std::string c;
    c.reserve(a.size());
    bool inWs = false;
    for (char ch : a) {
        if (ch == ' ') { if (!inWs && !c.empty()) c.push_back(' '); inWs = true; }
        else { c.push_back(ch); inWs = false; }
    }
    while (!c.empty() && c.back() == ' ') c.pop_back();
    // strip one leading article
    for (const char *art : {"the ", "a ", "an "}) {
        const size_t n = std::char_traits<char>::length(art);
        if (c.size() > n && c.compare(0, n, art) == 0) { c.erase(0, n); break; }
    }
    return c;
}

std::vector<std::string> splitTokens(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ' ') { if (!cur.empty()) { out.push_back(cur); cur.clear(); } }
        else cur.push_back(c);
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string getString(const json &obj, const char *key, const std::string &def = std::string()) {
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null() || !it->is_string())
        return def;
    return it->get<std::string>();
}

int getInt(const json &obj, const char *key, int def = 0) {
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null() || !it->is_number())
        return def;
    return it->get<int>();
}

double getDouble(const json &obj, const char *key, double def = 0.0) {
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null() || !it->is_number())
        return def;
    return it->get<double>();
}

bool getBool(const json &obj, const char *key, bool def = false) {
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null() || !it->is_boolean())
        return def;
    return it->get<bool>();
}

Title parseTitle(const json &t) {
    Title out;
    out.id      = getString(t, "id");
    out.title   = getString(t, "title");
    out.type    = getString(t, "type");
    out.runtime = getString(t, "runtime");
    out.runtimeMin = getInt(t, "runtimeMin");
    out.mediaKind = getString(t, "mediaKind");
    out.age     = getString(t, "age");
    out.desc    = getString(t, "desc");
    out.source  = getString(t, "source");
    out.dub     = getString(t, "dub");
    out.origTitle = getString(t, "origTitle");
    out.year    = getInt(t, "year");
    out.seasons = getInt(t, "seasons");
    out.tmdb    = getDouble(t, "tmdb");
    out.imdb    = getDouble(t, "imdb");
    out.g0      = getString(t, "g0");
    out.g1      = getString(t, "g1");
    out.ga      = getInt(t, "ga");
    auto git = t.find("genres");
    if (git != t.end() && git->is_array())
        for (const auto &g : *git)
            if (g.is_string())
                out.genres.push_back(g.get<std::string>());
    // Search cache (#14): fold the title + genres ONCE at load so search() doesn't re-fold them per query.
    out.normTitle = normForSearch(out.title);
    for (const auto &g : out.genres) { if (!out.normGenres.empty()) out.normGenres += ' '; out.normGenres += normForSearch(g); }
    // Same cache treatment for the original-language title (#new-bug), so e.g. IMDb-chart-only cards
    // like "Матрица" (origTitle "The Matrix") are findable by their well-known English name too.
    if (!out.origTitle.empty()) out.normOrigTitle = normForSearch(out.origTitle);
    return out;
}

Episode parseEpisode(const json &e) {
    Episode out;
    out.n        = getInt(e, "n");
    out.title    = getString(e, "title");
    out.dur      = getString(e, "dur");
    out.watched  = getBool(e, "watched");
    out.current  = getBool(e, "current");
    out.progress = getDouble(e, "progress");
    out.ga       = getInt(e, "ga");
    return out;
}

} // namespace

bool Catalog::loadFromFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    return loadFromString(ss.str());
}

bool Catalog::loadFromString(const std::string &jsonText) {
    m_loaded = false;
    m_titles.clear();
    m_order.clear();
    m_rows.clear();
    m_continue.clear();
    m_dubs.clear();
    m_sources.clear();
    m_episodes.clear();

    const json root = json::parse(jsonText, nullptr, false);
    if (root.is_discarded() || !root.is_object())
        return false;
    return loadFromTree(CatalogTree{root});
}

bool Catalog::loadFromTree(const CatalogTree &tree) {
    m_loaded = false;
    m_titles.clear();
    m_order.clear();
    m_rows.clear();
    m_continue.clear();
    m_dubs.clear();
    m_sources.clear();
    m_episodes.clear();

    const json &root = tree.root;
    if (!root.is_object())
        return false;

    // sources
    if (auto it = root.find("sources"); it != root.end() && it->is_array())
        for (const auto &s : *it)
            if (s.is_string())
                m_sources.push_back(s.get<std::string>());

    // dubs
    if (auto it = root.find("dubs"); it != root.end() && it->is_array()) {
        for (const auto &d : *it) {
            if (!d.is_object())
                continue;
            Dub dub;
            dub.id     = getString(d, "id");
            dub.name   = getString(d, "name");
            dub.note   = getString(d, "note");
            dub.source = getString(d, "source");
            dub.other  = getBool(d, "other");
            m_dubs.push_back(std::move(dub));
        }
    }

    // titles (object id -> fields); preserve catalog order via m_order
    if (auto it = root.find("titles"); it != root.end() && it->is_object()) {
        for (auto entry = it->begin(); entry != it->end(); ++entry) {
            if (!entry.value().is_object())
                continue;
            Title t = parseTitle(entry.value());
            if (t.id.empty())
                t.id = entry.key();
            m_order.push_back(t.id);
            m_titles.emplace(t.id, std::move(t));
        }
    }

    // homeRows (array of {key,title,items[]})
    if (auto it = root.find("homeRows"); it != root.end() && it->is_array()) {
        for (const auto &r : *it) {
            if (!r.is_object())
                continue;
            HomeRow row;
            row.key   = getString(r, "key");
            row.title = getString(r, "title");
            if (auto items = r.find("items"); items != r.end() && items->is_array())
                for (const auto &id : *items)
                    if (id.is_string())
                        row.items.push_back(id.get<std::string>());
            m_rows.push_back(std::move(row));
        }
    }

    // continue (array)
    if (auto it = root.find("continue"); it != root.end() && it->is_array()) {
        for (const auto &c : *it) {
            if (!c.is_object())
                continue;
            ContinueItem ci;
            ci.id       = getString(c, "id");
            ci.s        = getInt(c, "s");
            ci.e        = getInt(c, "e");
            ci.ep       = getString(c, "ep");
            ci.progress = getDouble(c, "progress");
            ci.left     = getString(c, "left");
            m_continue.push_back(std::move(ci));
        }
    }

    // episodes (object id -> object season -> array)
    if (auto it = root.find("episodes"); it != root.end() && it->is_object()) {
        for (auto byId = it->begin(); byId != it->end(); ++byId) {
            if (!byId.value().is_object())
                continue;
            std::map<int, std::vector<Episode>> seasons;
            for (auto bySeason = byId.value().begin(); bySeason != byId.value().end(); ++bySeason) {
                if (!bySeason.value().is_array())
                    continue;
                int season = 0;
                try {
                    season = std::stoi(bySeason.key());
                } catch (...) {
                    continue;
                }
                std::vector<Episode> list;
                for (const auto &e : bySeason.value())
                    if (e.is_object())
                        list.push_back(parseEpisode(e));
                seasons.emplace(season, std::move(list));
            }
            m_episodes.emplace(byId.key(), std::move(seasons));
        }
    }

    m_loaded = true;
    return true;
}

std::optional<Title> Catalog::title(const std::string &id) const {
    auto it = m_titles.find(id);
    if (it == m_titles.end())
        return std::nullopt;
    return it->second;
}

std::vector<Title> Catalog::all() const {
    std::vector<Title> out;
    out.reserve(m_order.size());
    for (const auto &id : m_order) {
        auto it = m_titles.find(id);
        if (it != m_titles.end())
            out.push_back(it->second);
    }
    return out;
}

std::vector<Title> Catalog::byType(const std::string &type) const {
    std::vector<Title> out;
    for (const auto &id : m_order) {
        auto it = m_titles.find(id);
        if (it != m_titles.end() && it->second.type == type)
            out.push_back(it->second);
    }
    return out;
}

std::vector<HomeRow> Catalog::homeRows() const {
    return m_rows;
}

std::vector<Title> Catalog::rowItems(const std::string &key) const {
    std::vector<Title> out;
    for (const auto &row : m_rows) {
        if (row.key != key)
            continue;
        for (const auto &id : row.items) {
            auto it = m_titles.find(id);
            if (it != m_titles.end())
                out.push_back(it->second);
        }
        break;
    }
    return out;
}

std::vector<ContinueItem> Catalog::continueItems() const {
    std::vector<ContinueItem> out;
    out.reserve(m_continue.size());
    for (ContinueItem ci : m_continue) {
        auto it = m_titles.find(ci.id);
        if (it != m_titles.end()) {
            ci.title = it->second.title;
            ci.g0    = it->second.g0;
            ci.g1    = it->second.g1;
            ci.ga    = it->second.ga;
        }
        out.push_back(std::move(ci));
    }
    return out;
}

std::vector<Episode> Catalog::episodes(const std::string &id, int season) const {
    auto byId = m_episodes.find(id);
    if (byId != m_episodes.end()) {
        auto bySeason = byId->second.find(season);
        if (bySeason != byId->second.end())
            return bySeason->second;
    }

    // A KNOWN title with no explicit episode list for this season must NOT fall through to the
    // generic placeholder below: a movie has no seasons at all, and a real series' out-of-range
    // season has no episodes either (mirrors /api/umedia/series's own "never clamp" 404 guard in
    // server/main.cpp — same bug class, see its "A requested season beyond the real season count"
    // comment). Only a genuinely-UNKNOWN id (not present in m_titles at all) gets the placeholder.
    if (auto knownTitle = m_titles.find(id); knownTitle != m_titles.end()) {
        if (knownTitle->second.type != "series" || season < 1 || season > knownTitle->second.seasons)
            return {};
    }

    // No explicit episode list (e.g. a live series without per-episode metadata). Generate NEUTRAL
    // numbered placeholders — NO fabricated watched/current/progress, so a never-watched series never
    // reports a phantom "currently watching" state (real watch state is overlaid from ProgressStore).
    std::vector<Episode> out;
    out.reserve(8);
    for (int i = 0; i < 8; ++i) {
        Episode ep;
        ep.n     = i + 1;
        ep.title = "Серия " + std::to_string(i + 1);
        ep.dur   = "~45 мин";
        ep.ga    = 100 + i * 16;
        out.push_back(std::move(ep));
    }
    return out;
}

std::vector<Dub> Catalog::dubs() const {
    return m_dubs;
}

std::vector<std::string> Catalog::sources() const {
    return m_sources;
}

std::vector<Title> Catalog::search(const std::string &query) const {
    const std::string nq = normForSearch(query);
    if (nq.empty())
        return all();
    const std::vector<std::string> qtokens = splitTokens(nq);

    std::vector<Title> out;
    for (const auto &id : m_order) {
        auto it = m_titles.find(id);
        if (it == m_titles.end())
            continue;
        const Title &t = it->second;
        const std::string &nt = t.normTitle;   // precomputed at load (#14) — no per-query re-fold
        // Match if the normalized query is a substring of the normalized title, OR every query token
        // appears somewhere in the title (handles reordered / partial words like "furious fast").
        bool match = contains(nt, nq);
        if (!match && !qtokens.empty()) {
            match = true;
            for (const auto &tok : qtokens)
                if (!contains(nt, tok)) { match = false; break; }
        }
        if (!match && !t.normOrigTitle.empty()) {
            // Same substring-or-all-tokens test against the original-language title (#new-bug), so
            // IMDb-chart cards that only display a Russian title (e.g. "Матрица") are still found by
            // their well-known English name ("matrix" -> origTitle "The Matrix").
            const std::string &no = t.normOrigTitle;
            match = contains(no, nq);
            if (!match && !qtokens.empty()) {
                match = true;
                for (const auto &tok : qtokens)
                    if (!contains(no, tok)) { match = false; break; }
            }
        }
        if (!match && t.year > 0 && !nq.empty() &&
            std::all_of(nq.begin(), nq.end(), [](unsigned char ch) { return std::isdigit(ch); })) {
            // Digit query → match years that START with it ("199"→1990s, "2021"→2021). A prefix test
            // (not substring) so "0" never matches 2010 and a year-0 title never matches a digit query.
            const std::string ys = std::to_string(t.year);
            match = ys.rfind(nq, 0) == 0;
        }
        if (!match && !t.normGenres.empty())
            match = contains(t.normGenres, nq);   // precomputed space-joined normalized genres (#14)
        if (match)
            out.push_back(t);
    }
    return out;
}

} // namespace ump
