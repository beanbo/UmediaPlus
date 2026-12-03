#pragma once
// HTTP transport port (docs/12). Adapters depend on this interface, never on a concrete client,
// so unit tests inject a fake that serves captured fixtures (no network) and the server injects a
// real cpp-httplib-backed client. Keeps core/ free of httplib/ws2_32.
#include "Result.h"
#include <map>
#include <string>

namespace ump {

struct HttpResponse {
    int status = 0;
    std::string body;
    std::map<std::string, std::string> headers;
};

using HttpHeaders = std::map<std::string, std::string>;

class IHttpClient {
public:
    virtual ~IHttpClient() = default;

    // GET url with optional request headers. Returns the body on a 2xx; maps transport/HTTP
    // failures to a SourceError (Network on connect/timeout, RateLimited on 429/503,
    // Blocked on 403, NotFound on 404).
    virtual Result<HttpResponse> get(const std::string &url, const HttpHeaders &headers = {}) = 0;

    // POST a body (e.g. JSON) to url. Used by APIs that don't expose GET (TorrServer /torrents).
    virtual Result<HttpResponse> post(const std::string &url, const std::string &body,
                                      const std::string &contentType = "application/json",
                                      const HttpHeaders &headers = {}) = 0;

    // Generic request for HTTP methods beyond GET/POST (e.g. WebDAV PROPFIND). DEFAULT-IMPLEMENTED so
    // existing clients/fakes need no change: GET/POST route to the dedicated methods, anything else
    // returns Unsupported. A transport that speaks arbitrary verbs (HttplibHttpClient) overrides this;
    // a test fake overrides it to serve a PROPFIND fixture.
    virtual Result<HttpResponse> request(const std::string &method, const std::string &url,
                                         const HttpHeaders &headers = {}, const std::string &body = {},
                                         const std::string &contentType = "application/xml") {
        if (method == "GET")  return get(url, headers);
        if (method == "POST") return post(url, body, contentType, headers);
        return SourceError::Unsupported;
    }
};

} // namespace ump
