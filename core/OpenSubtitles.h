#pragma once
// Thin client for the OpenSubtitles REST API (api.opensubtitles.com, the legal/official v1 API). We
// look up subtitles for a title by its IMDb id and resolve a chosen subtitle file to a temporary
// download link — no scraping, no baked-in content, everything fetched live with the user's own API
// key. If no API key is configured the client is disabled and every call degrades to
// SourceError::Unsupported (no network touched), exactly like JellyfinAdapter when it lacks a key.
//
// API (JSON):
//   GET  https://api.opensubtitles.com/api/v1/subtitles?imdb_id={digitsOnly}&languages={languages}
//        -> data[].attributes.{language,release,files[0].file_id}
//   POST https://api.opensubtitles.com/api/v1/download   body {"file_id": <int>}
//        -> {"link":"https://.../sub.srt"}
// Auth: every request carries the key in the "Api-Key" header plus a "User-Agent" the API requires.
// The imdb_id query param must be DIGITS ONLY — a leading "tt" (e.g. "tt0133093") is stripped to
// "0133093" before the request.
#include "ports/IHttpClient.h"
#include "ports/Result.h"

#include <string>
#include <vector>

namespace ump {

// One subtitle candidate returned by search(): the language (ISO code as the API reports it), the
// opaque file id used to request a download link, and a human-readable release/upload label.
struct SubInfo {
    std::string language;
    std::string fileId;
    std::string release;
};

class OpenSubtitles {
public:
    // apiKey is an OpenSubtitles consumer API key; empty disables the client (see enabled()). apiBase
    // overrides the API root (default https://api.opensubtitles.com/api/v1) — for a proxy or test mock.
    OpenSubtitles(IHttpClient &http, std::string apiKey, std::string apiBase = "");

    bool enabled() const { return !apiKey_.empty(); }

    // Subtitles for a title. imdbId may be "tt0133093" or "0133093"; the leading "tt" is stripped so
    // the API sees digits only. languages is the raw API filter (e.g. "en", "en,es"); passed through.
    Result<std::vector<SubInfo>> search(const std::string &imdbId, const std::string &languages) const;

    // Resolve a SubInfo::fileId to a (temporary) direct download link.
    Result<std::string> downloadLink(const std::string &fileId) const;

private:
    IHttpClient &http_;
    std::string  apiKey_;
    std::string  base_;   // API root (no trailing slash)

    // Common headers the API requires on every request (auth + UA + Accept).
    HttpHeaders authHeaders() const;
};

} // namespace ump
