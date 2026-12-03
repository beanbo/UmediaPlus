#pragma once
// Real source adapter for the legal, paid Umedia provider (umedia.click).
// Implements the doc-12 ISourceAdapter against the live XML API documented in
// docs/13-umedia-adapter-spec.md. Depends only on the IHttpClient port, so it is unit-tested
// against captured fixtures (tests/fixtures/umedia/*.xml) and driven live by the gateway.
//
// Umedia is NOT a pirate CDN — it is the owner's paid subscription provider serving a documented
// XML catalogue. The project's "no pirate scrapers" rule does not apply to it.
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"
#include "UmediaXml.h"
#include <utility>

namespace ump {

class UmediaAdapter : public ISourceAdapter {
public:
    explicit UmediaAdapter(IHttpClient &http) : http_(http) {}
    UmediaAdapter(IHttpClient &http, std::string nativeAgent) : http_(http), nativeAgent_(std::move(nativeAgent)) {}

    std::string  id() const override { return "umedia"; }
    AdapterKind  kind() const override { return AdapterKind::Video; }
    Capabilities capabilities() const override { return {.search = true, .seasons = true, .dubs = true}; }
    int          priority() const override { return 10; }   // ahead of the demo fallback (100)

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<std::vector<MediaOffer>> seasonOffers(const std::string &ref, std::optional<int> season,
                                                  std::optional<int> episode, int &seasonCount);
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    // Umedia-specific: surface a tree node as catalog candidates. ref == "" fetches the root
    // tv.xml; otherwise ref is a playlist_url (normalized or not). Used by the gateway to project
    // the live Umedia tree into the app's catalog without an external metadata provider.
    Result<std::vector<SearchResult>> browse(const std::string &ref);

private:
    IHttpClient &http_;
    std::string nativeAgent_;

    Result<std::vector<umedia::Channel>> fetchChannels(const std::string &ref);
    SearchResult toResult(const umedia::Channel &ch) const;
    HttpHeaders cdnHeaders() const;
};

} // namespace ump
