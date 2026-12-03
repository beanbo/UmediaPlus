#include "OpenSubtitles.h"

#include <nlohmann/json.hpp>

#include <cctype>

namespace ump {
namespace {

using json = nlohmann::json;

const std::string kBase = "https://api.opensubtitles.com/api/v1";

std::string urlEncode(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 0x0F]; }
    }
    return out;
}

// The API wants imdb_id as a bare number: drop a leading "tt" (any casing) and keep only digits.
// "tt0133093" -> "0133093", "0133093" -> "0133093", "tt12 34" -> "1234".
std::string imdbDigits(const std::string &imdbId) {
    size_t i = 0;
    if (imdbId.size() >= 2 && (imdbId[0] == 't' || imdbId[0] == 'T')
                           && (imdbId[1] == 't' || imdbId[1] == 'T'))
        i = 2;
    std::string out;
    for (; i < imdbId.size(); ++i)
        if (std::isdigit(static_cast<unsigned char>(imdbId[i]))) out += imdbId[i];
    return out;
}

// A JSON number or string field rendered as a string (the API returns file_id as a number; we expose
// it as a string so callers don't depend on the numeric type). Returns "" if absent/unsuitable.
std::string idToString(const json &v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number_unsigned()) return std::to_string(v.get<unsigned long long>());
    // A float-typed id would lose precision through a double cast — reject it ("" => not downloadable)
    // rather than silently produce a wrong integer.
    return {};
}

std::string strField(const json &o, const char *k) {
    return (o.is_object() && o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : std::string();
}

// Map an HTTP status to a SourceError exactly like JellyfinAdapter::apiGet (docs/12 "degrade").
SourceError statusError(int status) {
    if (status == 401 || status == 403) return SourceError::Blocked;
    if (status == 404) return SourceError::NotFound;
    if (status == 429 || status == 503) return SourceError::RateLimited;
    return SourceError::Network;
}

} // namespace

OpenSubtitles::OpenSubtitles(IHttpClient &http, std::string apiKey, std::string apiBase)
    : http_(http), apiKey_(std::move(apiKey)), base_(apiBase.empty() ? kBase : std::move(apiBase)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

HttpHeaders OpenSubtitles::authHeaders() const {
    return HttpHeaders{
        {"Api-Key", apiKey_},
        {"User-Agent", "UmediaPlus v1"},
        {"Accept", "application/json"},
    };
}

Result<std::vector<SubInfo>>
OpenSubtitles::search(const std::string &imdbId, const std::string &languages) const {
    if (!enabled()) return SourceError::Unsupported;   // no key -> no network

    const std::string digits = imdbDigits(imdbId);
    std::string url = base_ + "/subtitles?imdb_id=" + urlEncode(digits);
    if (!languages.empty()) url += "&languages=" + urlEncode(languages);

    auto resp = http_.get(url, authHeaders());
    if (!resp) return resp.error();
    if (resp->status < 200 || resp->status >= 300) return statusError(resp->status);

    const json j = json::parse(resp->body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("data") || !j["data"].is_array())
        return std::vector<SubInfo>{};   // empty / unexpected -> degrade

    std::vector<SubInfo> out;
    for (const auto &item : j["data"]) {
        if (!item.is_object() || !item.contains("attributes") || !item["attributes"].is_object())
            continue;
        const json &attr = item["attributes"];

        SubInfo s;
        s.language = strField(attr, "language");
        s.release  = strField(attr, "release");
        if (attr.contains("files") && attr["files"].is_array() && !attr["files"].empty()) {
            const json &f0 = attr["files"][0];
            if (f0.is_object() && f0.contains("file_id")) s.fileId = idToString(f0["file_id"]);
        }
        // Only surface candidates we can actually download (a file id is the only required field).
        if (s.fileId.empty()) continue;
        out.push_back(std::move(s));
    }
    return out;
}

Result<std::string> OpenSubtitles::downloadLink(const std::string &fileId) const {
    if (!enabled()) return SourceError::Unsupported;   // no key -> no network

    // The API expects file_id as a JSON integer. A non-numeric/empty id can never succeed, so reject it
    // WITHOUT a network call — a wasted POST would burn one of the user's metered daily download credits.
    long long fid = 0;
    try { fid = std::stoll(fileId); } catch (...) { return SourceError::NotFound; }
    if (fid <= 0) return SourceError::NotFound;
    const json reqBody = json{{"file_id", fid}};

    auto resp = http_.post(base_ + "/download", reqBody.dump(), "application/json", authHeaders());
    if (!resp) return resp.error();
    if (resp->status < 200 || resp->status >= 300) return statusError(resp->status);

    const json j = json::parse(resp->body, nullptr, /*allow_exceptions=*/false);
    const std::string link = strField(j, "link");
    if (link.empty()) return SourceError::Parse;   // 2xx but no usable link -> Parse, not a crash
    return link;
}

} // namespace ump
