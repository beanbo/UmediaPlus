#pragma once
// Source adapter for a WebDAV share — the user's own NAS / Nextcloud / any WebDAV collection of
// video files (the local UMP_LOCAL_MEDIA_DIR source only covers files on this PC). Each video file in
// the collection projects as a movie card. We read the share LIVE over WebDAV (PROPFIND to list, GET to
// stream) and stream straight from it over the LAN. If no URL/credentials are configured the adapter is
// disabled and every call degrades to Unsupported/NotFound, exactly like JellyfinAdapter.
//
// Protocol:
//   PROPFIND {base}  Depth: 1  body=<propfind><prop><resourcetype/><getcontenttype/></prop></propfind>
//     -> 207 Multi-Status XML: one <d:response> per child; <d:href> is the child URL,
//        a <d:collection/> in <d:resourcetype> marks a directory (skipped).
//   GET {fileUrl}  -> the video bytes (self-contained, direct stream).
// Auth: HTTP Basic — "Authorization: Basic <base64(user:pass)>" header on EVERY request, including the
// stream GET. The offer carries that header so the player fetches the stream directly.
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <string>

namespace ump {

class WebDavAdapter : public ISourceAdapter {
public:
    // baseUrl is the collection URL, e.g. "http://nas:5005/media/" (trailing slash optional); user/pass
    // are the WebDAV Basic-auth credentials.
    WebDavAdapter(IHttpClient &http, std::string baseUrl, std::string user, std::string pass);

    std::string  id() const override { return "webdav"; }
    AdapterKind  kind() const override { return AdapterKind::Video; }
    Capabilities capabilities() const override { return {.search = true, .byImdbId = false, .byTitleYear = false, .seasons = false, .dubs = false}; }
    int          priority() const override { return 28; }
    bool         enabled() const override { return !base_.empty() && !user_.empty() && !pass_.empty(); }

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    // The share's video files as catalog candidates (movies) for the gateway's catalog row. Bounded.
    Result<std::vector<SearchResult>> listTitles(int limit = 60);

    // The absolute, direct-stream URL for a "webdav_"-prefixed id (recovers the encoded href). Public so
    // the catalog projection can pre-build a movie's playable URL without a second round-trip.
    std::string streamUrl(const std::string &canonicalId) const;

private:
    IHttpClient &http_;
    std::string  base_;    // normalized, no trailing slash
    std::string  user_;
    std::string  pass_;

    HttpHeaders authHeaders() const;                 // {"Authorization", "Basic <base64(user:pass)>"}
    // PROPFIND the collection (Depth: 1) and return the 207 body. Centralised status mapping
    // (401/403->Blocked, 404->NotFound, 429/503->RateLimited, other non-2xx->Network).
    Result<std::string> propfind();
};

} // namespace ump
