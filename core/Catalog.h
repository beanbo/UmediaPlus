#pragma once
#include "domain.h"
#include <string>
#include <vector>
#include <map>
#include <optional>

namespace ump {

struct CatalogTree;   // core/CatalogTree.h: an already parsed catalog document

// Loads and serves the catalog. Backed today by catalog.json (same file the Qt
// client embeds); later the façade over source adapters + TMDB identity.
class Catalog {
public:
    bool loadFromFile(const std::string &path);
    bool loadFromString(const std::string &json);
    // The same from the document already parsed (the gateway holds every catalog snapshot parsed): no second
    // DOM of it is built (perf 03.11.2026, G8 — a parse of the 1.3 MB snapshot left ~3 MB of heap behind).
    bool loadFromTree(const CatalogTree &tree);

    std::optional<Title> title(const std::string &id) const;
    std::vector<Title> all() const;
    std::vector<Title> byType(const std::string &type) const;     // "movie" | "series"
    std::vector<HomeRow> homeRows() const;
    std::vector<Title> rowItems(const std::string &key) const;    // titles for a home row
    std::vector<ContinueItem> continueItems() const;
    std::vector<Episode> episodes(const std::string &id, int season) const;
    std::vector<Dub> dubs() const;
    std::vector<std::string> sources() const;
    std::vector<Title> search(const std::string &query) const;
    std::string featuredId() const { return "fallout"; }

    bool loaded() const { return m_loaded; }

private:
    bool m_loaded = false;
    std::map<std::string, Title> m_titles;     // insertion order not preserved; see m_order
    std::vector<std::string> m_order;          // title ids in catalog order
    std::vector<HomeRow> m_rows;
    std::vector<ContinueItem> m_continue;
    std::vector<Dub> m_dubs;
    std::vector<std::string> m_sources;
    // episodes[id][season] -> list
    std::map<std::string, std::map<int, std::vector<Episode>>> m_episodes;
};

} // namespace ump
