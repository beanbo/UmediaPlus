#pragma once
// Source adapter for TorrServer (github.com/YouROK/TorrServer) — a local HTTP server that streams
// torrents over HTTP. Used here for legally-distributed public-domain content the user adds to their
// own TorrServer. We read its LIVE list (no curated/baked-in magnets) and expose each torrent's video
// file as a playable title. If TorrServer isn't running, every call degrades to empty / Network.
//
// API (POST JSON to {base}/torrents): {"action":"list"} -> torrents; {"action":"get","hash":H} ->
// torrent with file_stats[]. Stream: GET {base}/stream/<name>?link=<hash>&index=<fileId>&play.
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <string>

namespace ump {

class TorrServerAdapter : public ISourceAdapter {
public:
    // baseUrl e.g. "http://127.0.0.1:8090" (no trailing slash required).
    TorrServerAdapter(IHttpClient &http, std::string baseUrl);

    std::string  id() const override { return "torrserver"; }
    AdapterKind  kind() const override { return AdapterKind::Video; }
    Capabilities capabilities() const override { return {.search = true, .seasons = false, .dubs = false}; }
    int          priority() const override { return 20; }   // after umedia(10), before demo(100)

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    // All torrents in the running TorrServer as catalog candidates (for the gateway's catalog row).
    Result<std::vector<SearchResult>> listTitles();

    // Dynamic search backend: a user-configured Torznab indexer (Jackett/Prowlarr). The user runs and
    // points it at their own indexers — this client only consumes the normalized Torznab API (it does
    // NOT scrape any tracker itself), keeping us within docs/18's "no pirate-CDN scraper" rule.
    void setTorznab(std::string url, std::string apiKey);
    bool torznabEnabled() const { return !torznabUrl_.empty(); }

    // Find a torrent for `query` (+ optional year) via Torznab, add the best (most-seeded) result to
    // TorrServer, and return its "torr_<hash>" ref (getOffers/resolveStream then stream it). Returns
    // Unsupported when no indexer is configured, NotFound when nothing usable is found.
    Result<std::string> searchAndAdd(const std::string &query, std::optional<int> year);

    // The candidate LIST behind searchAndAdd, exposed so the user can pick a release themselves
    // (the player's «Источник» menu) instead of silently getting the most-seeded one. Read-only:
    // nothing is added to TorrServer. Sorted most-seeded first.
    struct Candidate { std::string title, link; long long seeders = 0; long long sizeBytes = 0; };
    Result<std::vector<Candidate>> searchCandidates(const std::string &query, std::optional<int> year);

    // Add one specific candidate (by its link, as returned from searchCandidates) to TorrServer.
    // Returns the "torr_<hash>" ref on success — same currency searchAndAdd returns.
    Result<std::string> addByLink(const std::string &link, const std::string &title);

    // Every file of an added torrent (the HDD downloader fetches a whole release, not one episode).
    // NotFound while TorrServer is still fetching the metadata — the file list arrives with it.
    struct FileInfo { int id = 0; std::string path; long long length = 0; };
    Result<std::vector<FileInfo>> listFiles(const std::string &hashOrRef);

    // The plain-HTTP URL that streams one file of an added torrent (Range-capable, ETag'd).
    std::string streamUrl(const std::string &hashOrRef, int fileId, const std::string &path) const;

    // Remove a torrent from TorrServer (its list and its piece cache). Used once a download finished.
    Result<bool> drop(const std::string &hashOrRef);

private:
    IHttpClient &http_;
    std::string  base_;   // normalized, no trailing slash
    std::string  torznabUrl_, torznabKey_;

    Result<std::string> torrentsAction(const std::string &jsonBody);   // POST /torrents
};

} // namespace ump
