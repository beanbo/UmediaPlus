#pragma once
#include "ports/SourceAdapter.h"

namespace ump {

// Demo adapter: a public test clip (Big Buck Bunny) with a few audio renditions so the whole
// pipeline is exercisable without a real source. Lowest priority — the registry's last-resort
// fallback behind real adapters (docs/12). No scrapers.
class DemoAdapter : public ISourceAdapter {
public:
    std::string  id() const override { return "demo"; }
    AdapterKind  kind() const override { return AdapterKind::Video; }
    Capabilities capabilities() const override { return {.search = false, .seasons = false, .dubs = true}; }
    int          priority() const override { return 100; }   // last-resort fallback

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;
};

} // namespace ump
