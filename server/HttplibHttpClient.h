#pragma once
// Real IHttpClient backed by cpp-httplib (header-only). Lives in server/ — not core/ — so the
// core library stays free of httplib/ws2_32. Plain HTTP only: this build has no OpenSSL, and
// umedia.click answers http:// with 200 directly (UmediaXml::normalizeUrl downgrades https refs).
#include <httplib.h>

#include "ports/IHttpClient.h"
#include "Gunzip.h"

#include <cctype>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ump {

class HttplibHttpClient : public IHttpClient {
public:
    // Defaults = the gateway's general-purpose client: 8 s connect / 30 s read, and UMP_HTTP_PROXY
    // honoured. A second instance with honorProxy=false and tighter timeouts serves the TMDB relay:
    // the proxy the launcher sets (the Xray tunnel on :10809) exits on the SAME VPS the relay runs
    // on, so routing relay calls through it only adds a hop, a second failure point and a shared
    // exit IP against the relay's per-IP rate limit — and the relay is plain HTTP, reachable direct.
    // keepAlive: GETs reuse a connection per host (a small idle pool) instead of a new TCP connection — and,
    // behind UMP_HTTP_PROXY, a new proxy handshake — per request. For umedia's listings (perf audit
    // 03.11.2026, P5); the other users of this class keep one connection per request.
    explicit HttplibHttpClient(bool honorProxy = true, int connectSec = 8, int readSec = 30,
                               bool keepAlive = false, int maxRequestMs = 0)
        : honorProxy_(honorProxy), connectSec_(connectSec), readSec_(readSec), keepAlive_(keepAlive),
          maxRequestMs_(maxRequestMs) {}

    Result<HttpResponse> get(const std::string &url, const HttpHeaders &headers = {}) override {
        std::string base, path;
        if (!split(url, base, path)) return SourceError::Network;
        if (keepAlive_) {
            // A pooled connection the server has meanwhile closed fails the request without it ever
            // reaching the server: that one is asked again on a fresh connection.
            for (int attempt = 0; attempt < 2; ++attempt) {
                bool reused = false;
                std::unique_ptr<httplib::Client> cli = take(base, reused);
                auto res = cli->Get(path.c_str(), toHeaders(headers));
                if (!res && reused && attempt == 0) continue;
                if (res) give(base, std::move(cli));
                return wrap(res);
            }
        }
        httplib::Client cli(base);
        configure(cli);
        auto res = cli.Get(path.c_str(), toHeaders(headers));
        return wrap(res);
    }

    Result<HttpResponse> post(const std::string &url, const std::string &body,
                              const std::string &contentType = "application/json",
                              const HttpHeaders &headers = {}) override {
        std::string base, path;
        if (!split(url, base, path)) return SourceError::Network;
        httplib::Client cli(base);
        configure(cli);
        auto res = cli.Post(path.c_str(), toHeaders(headers), body, contentType.c_str());
        return wrap(res);
    }

    // Arbitrary HTTP method (WebDAV PROPFIND etc.) via httplib's low-level send().
    Result<HttpResponse> request(const std::string &method, const std::string &url,
                                 const HttpHeaders &headers = {}, const std::string &body = {},
                                 const std::string &contentType = "application/xml") override {
        if (method == "GET")  return get(url, headers);
        if (method == "POST") return post(url, body, contentType, headers);
        std::string base, path;
        if (!split(url, base, path)) return SourceError::Network;
        httplib::Client cli(base);
        configure(cli);
        httplib::Request req;
        req.method = method;
        req.path = path;
        req.headers = toHeaders(headers);
        if (!body.empty()) { req.body = body; req.set_header("Content-Type", contentType); }
        auto res = cli.send(req);
        return wrap(res);
    }

private:
    // Split "scheme://host[:port]/path?query" into a base ("scheme://host:port") and the path. The
    // authority ends at the first '/', '?' or '#' so a pathless URL with a query keeps its query.
    static bool split(const std::string &url, std::string &base, std::string &path) {
        const auto schemeEnd = url.find("://");
        if (schemeEnd == std::string::npos) return false;
        const auto authEnd = url.find_first_of("/?#", schemeEnd + 3);
        base = (authEnd == std::string::npos) ? url : url.substr(0, authEnd);
        path = (authEnd == std::string::npos) ? "/" : url.substr(authEnd);
        if (path.empty() || path.front() != '/') path = "/" + path;
        return true;
    }
    bool honorProxy_ = true;
    int connectSec_ = 8;
    int readSec_ = 30;
    bool keepAlive_ = false;
    int maxRequestMs_ = 0;
    std::mutex poolMu_;
    std::map<std::string, std::vector<std::unique_ptr<httplib::Client>>> idle_;

    std::unique_ptr<httplib::Client> take(const std::string &base, bool &reused) {
        {
            std::lock_guard<std::mutex> lk(poolMu_);
            auto &v = idle_[base];
            if (!v.empty()) {
                auto cli = std::move(v.back());
                v.pop_back();
                reused = true;
                return cli;
            }
        }
        reused = false;
        auto cli = std::make_unique<httplib::Client>(base);
        configure(*cli);
        cli->set_keep_alive(true);
        return cli;
    }
    void give(const std::string &base, std::unique_ptr<httplib::Client> cli) {
        std::lock_guard<std::mutex> lk(poolMu_);
        auto &v = idle_[base];
        if (v.size() < 4) v.push_back(std::move(cli));   // more parallel requests than that: let the extra close
    }

    void configure(httplib::Client &cli) const {
        cli.set_connection_timeout(connectSec_, 0);
        cli.set_read_timeout(readSec_, 0);
        if (maxRequestMs_ > 0) cli.set_max_timeout(maxRequestMs_);
        cli.set_follow_location(true);
        // Leave Content-Encoding to wrap(): this httplib has no zlib, so with decompression on a gzip
        // body (which the TMDB relay sends even unasked — see Gunzip.h) failed the whole request.
        cli.set_decompress(false);
        if (!honorProxy_) return;
        // Optional: route gateway HTTP fetches through an HTTP proxy (e.g. the user's proxy VM, which
        // reaches the mirror image CDN imagetmdb.com used by /api/img poster backfill). OFF unless
        // UMP_HTTP_PROXY is set, so the umedia crawl stays on the direct local-ISP path by default.
        // Format: "[http://]host:port". Plain-HTTP targets only (this build has no OpenSSL / TLS).
        if (const char *p = std::getenv("UMP_HTTP_PROXY"); p && *p) {
            std::string s = p;
            if (auto pos = s.find("://"); pos != std::string::npos) s = s.substr(pos + 3);
            while (!s.empty() && (s.back() == '/' || s.back() == ' ')) s.pop_back();
            if (const auto colon = s.rfind(':'); colon != std::string::npos) {
                try { cli.set_proxy(s.substr(0, colon), std::stoi(s.substr(colon + 1))); } catch (...) {}
            }
        }
    }
    static httplib::Headers toHeaders(const HttpHeaders &headers) {
        httplib::Headers h;
        for (const auto &[k, v] : headers) h.emplace(k, v);
        return h;
    }
    static Result<HttpResponse> wrap(const httplib::Result &res) {
        if (!res) return SourceError::Network;
        HttpResponse out;
        out.status = res->status;
        out.body = res->body;
        for (const auto &[k, v] : res->headers) out.headers[k] = v;
        std::string enc = res->get_header_value("Content-Encoding");
        for (auto &c : enc) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (!out.body.empty() && (enc == "gzip" || enc == "x-gzip" || enc == "deflate")) {
            // The transfer worked; only an undecodable payload is wrong — Parse, like a truncated
            // document, not Network (callers treat both as transient, but the log says which). An
            // error status keeps its status either way: a 404 stays a 404, and whether it is definitive
            // is the caller's call from the body (Tmdb::apiGet: only TMDB's JSON error is "not found"
            // — an undecodable body fails that test, which is the safe direction).
            std::string plain;
            if (!gunzipBody(out.body, plain)) {
                if (out.status >= 200 && out.status < 300) return SourceError::Parse;
                return out;
            }
            out.body.swap(plain);
            for (auto it = out.headers.begin(); it != out.headers.end();) {
                std::string k = it->first;
                for (auto &c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                it = (k == "content-encoding" || k == "content-length") ? out.headers.erase(it) : std::next(it);
            }
        }
        return out;
    }
};

} // namespace ump
