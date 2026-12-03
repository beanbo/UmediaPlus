#pragma once
// A TLS-capable IHttpClient backed by the system curl.exe (Windows 10+ ships one at
// System32\curl.exe, built with Schannel). The gateway's vendored cpp-httplib has no OpenSSL, so it
// cannot talk HTTPS (server/CMakeLists.txt) — fine for umedia.click (plain http), but YouTube Music's
// InnerTube endpoints are https-only. Rather than pull an OpenSSL 3.x toolchain or stand up a VPS
// relay, this routes one adapter's requests through curl, which does TLS and honours the proxy env.
// Only the YouTubeMusicAdapter uses it; every other adapter keeps the httplib client.
//
// Bodies and responses go through temp files (curl -o / --data-binary @file) so nothing depends on the
// shell's quoting or argument-length limits; the HTTP status comes back on stdout via -w.
//
// setProxyWithFallback (UMP_YTMUSIC_PROXY, main.cpp): requests leave through that proxy while it answers
// and go DIRECT while it does not. A request through the proxy that gets no HTTP answer at all (tunnel
// down, refused, timed out) is repeated directly at once, and the proxy is then left alone for
// kProxyRetryMs before it is tried again - a dead tunnel costs one failed attempt a minute, not one per
// request. Any HTTP answer, an error status included, is the upstream's word and is never retried.
//
// Credentials stay off the command line. A signed-in YouTube Music request (YtCookieAuth.h) carries the
// account's cookies and an Authorization header; on curl's command line any process of this user could read
// them, and process-auditing tools log command lines. So Cookie / Authorization / Proxy-Authorization go to
// curl in a temp header file (-H @file, curl 7.55+), removed as soon as the run is over. Requests without
// such a header run exactly as before.
//
// SINCE 03.11.2026 (perf audit P8) a request goes out through WinHTTP with kept-alive connections by default
// (server/WinHttpClient.h: the same route, timeouts, decoding, no redirects/cookies — no process, no new TLS
// handshake per call). curl.exe stays: UMP_HTTP_CLIENT=curl puts every request back on it, and a request
// whose proxy WinHTTP cannot speak (socks, https, user:pass@) runs through curl as before.
#include "Subprocess.h"
#include "WinHttpClient.h"
#include "ports/IHttpClient.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace umpgw {

// Which program carries the requests (see the header note).
enum class HttpBackend { WinHttp, Curl };

class CurlHttpClient : public ump::IHttpClient {
public:
    explicit CurlHttpClient(std::string curlExe = "C:/Windows/System32/curl.exe",
                            std::string proxy = {}, int maxSec = 30)
        : curl_(std::move(curlExe)), proxy_(std::move(proxy)), maxSec_(maxSec) {
        if (proxy_.empty())
            if (const char *p = std::getenv("UMP_HTTP_PROXY"); p && *p) proxy_ = p;   // else curl's own env
#ifdef _WIN32
        const char *b = std::getenv("UMP_HTTP_CLIENT");
        backend_ = (b && std::string(b) == "curl") ? HttpBackend::Curl : HttpBackend::WinHttp;
#else
        backend_ = HttpBackend::Curl;
#endif
    }

    // Set once, before the first request (tests pick one; the gateway leaves the default / UMP_HTTP_CLIENT).
    void setBackend(HttpBackend b) {
#ifdef _WIN32
        backend_ = b;
#else
        (void)b;
#endif
    }
    HttpBackend backend() const { return backend_; }

    ump::Result<ump::HttpResponse> get(const std::string &url, const ump::HttpHeaders &headers = {}) override {
        return run("GET", url, headers, {}, {});
    }
    ump::Result<ump::HttpResponse> post(const std::string &url, const std::string &body,
                                        const std::string &contentType = "application/json",
                                        const ump::HttpHeaders &headers = {}) override {
        return run("POST", url, headers, body, contentType);
    }
    ump::Result<ump::HttpResponse> request(const std::string &method, const std::string &url,
                                           const ump::HttpHeaders &headers = {}, const std::string &body = {},
                                           const std::string &contentType = "application/xml") override {
        return run(method, url, headers, body, contentType);
    }

    // See the header note. Set once, before the first request (main.cpp does it at startup).
    void setProxyWithFallback(std::string proxy) {
        proxy_ = std::move(proxy);
        fallbackDirect_ = !proxy_.empty();
    }
    static constexpr long long kProxyRetryMs = 60 * 1000;
    // How requests actually went, for /api/health: through the proxy, direct, and how often the proxy
    // gave no answer and the request was repeated directly; proxyDownUntilMs > now = being skipped.
    struct RouteStats {
        std::string proxy;
        bool fallbackDirect = false;
        long long viaProxy = 0, direct = 0, fallbacks = 0, proxyDownUntilMs = 0;
        std::string backend;      // "winhttp" / "curl"
        long long curlRuns = 0;   // requests that ran curl.exe (the backend, or a proxy WinHTTP cannot use)
    };
    RouteStats routeStats() const {
        return {proxy_, fallbackDirect_, viaProxy_.load(), direct_.load(), fallbacks_.load(), proxyDownUntilMs_.load(),
                backend_ == HttpBackend::WinHttp ? "winhttp" : "curl", curlRuns_.load()};
    }

    // A header that carries credentials: it goes to curl through a temp file, never on the command line.
    static bool isSecretHeader(const std::string &name) {
        std::string n;
        for (char c : name) n.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        return n == "cookie" || n == "x-api-key" || n == "authorization" || n == "proxy-authorization";
    }
    // Tests only: sees every curl command line before it runs (what stays off it, and the header file).
    void setCommandLineObserver(std::function<void(const std::vector<std::string> &)> f) { observer_ = std::move(f); }

private:
    std::string curl_, proxy_;
    int maxSec_;
    bool fallbackDirect_ = false;
    HttpBackend backend_ = HttpBackend::Curl;
    std::atomic<long long> viaProxy_{0}, direct_{0}, fallbacks_{0}, proxyDownUntilMs_{0}, curlRuns_{0};
    std::atomic<bool> proxyDown_{false};   // one log line when an outage starts, one when it ends
    std::function<void(const std::vector<std::string> &)> observer_;
#ifdef _WIN32
    std::once_flag winhttpOnce_;
    std::unique_ptr<WinHttpTransport> winhttp_;   // its sessions = the kept-alive connections
    WinHttpTransport &winhttp() {
        std::call_once(winhttpOnce_, [this] { winhttp_ = std::make_unique<WinHttpTransport>(10); });
        return *winhttp_;
    }
#endif

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    ump::Result<ump::HttpResponse> run(const std::string &method, const std::string &url,
                                       const ump::HttpHeaders &headers, const std::string &body,
                                       const std::string &contentType) {
        if (!fallbackDirect_)   // the plain client: proxy_ (UMP_HTTP_PROXY), else curl's own env
            return attempt(method, url, headers, body, contentType, proxy_, false);
        if (nowMs() < proxyDownUntilMs_.load()) {
            ++direct_;
            return attempt(method, url, headers, body, contentType, {}, true);
        }
        auto r = attempt(method, url, headers, body, contentType, proxy_, false);
        if (r) {
            ++viaProxy_;
            if (proxyDown_.exchange(false))
                std::cout << "YouTube Music: proxy " << proxy_ << " answers again" << std::endl;
            return r;
        }
        // No HTTP answer through the proxy: skip it for a while, and repeat this request directly.
        proxyDownUntilMs_.store(nowMs() + kProxyRetryMs);
        if (!proxyDown_.exchange(true))
            std::cout << "YouTube Music: proxy " << proxy_ << " gave no answer - going direct, retrying it every "
                      << kProxyRetryMs / 1000 << " s" << std::endl;
        ++fallbacks_;
        ++direct_;
        return attempt(method, url, headers, body, contentType, {}, true);
    }

    static std::string uniqueTmp(const char *tag) {
        static std::atomic<unsigned long long> ctr{0};
        auto dir = std::filesystem::temp_directory_path();
        return (dir / ("ump_yt_" + std::string(tag) + "_" +
                       std::to_string(static_cast<unsigned long long>(
#ifdef _WIN32
                           GetCurrentProcessId()
#else
                           ::getpid()
#endif
                           ) ) + "_" + std::to_string(ctr.fetch_add(1)) + ".tmp")).string();
    }

    // One request. `proxy` non-empty = through it; `noProxy` = direct even if the environment names a
    // proxy (curl reads HTTPS_PROXY itself; the fallback must really be direct); neither = curl's own
    // environment rules. WinHTTP when that is the backend and it can speak to the proxy, else one curl run.
    ump::Result<ump::HttpResponse> attempt(const std::string &method, const std::string &url,
                                           const ump::HttpHeaders &headers, const std::string &body,
                                           const std::string &contentType, const std::string &proxy,
                                           bool noProxy) {
#ifdef _WIN32
        if (backend_ == HttpBackend::WinHttp) {
            const std::string route = !proxy.empty() ? proxy : noProxy ? std::string() : curlEnvProxyFor(url);
            std::string hostPort;
            if (route.empty() || (winHttpProxyServer(route, hostPort) && !winHttpSkipsProxyFor(url)))
                return winhttp().send(method, url, headers, body, contentType, hostPort, maxSec_);
        }
#endif
        ++curlRuns_;
        const std::string respFile = uniqueTmp("resp");
        std::string bodyFile, headerFile;
        std::vector<std::string> args = {
            "-s", "-S", "--compressed", "--connect-timeout", "10", "--max-time", std::to_string(maxSec_),
            "-o", respFile, "-w", "UMPSTATUS:%{http_code}\n", "-X", method,
        };
        // An explicit proxy is used for every host: `--noproxy ""` overrides a NO_PROXY from the environment
        // (curl honours it even with --proxy), which would otherwise quietly send some hosts direct.
        if (!proxy.empty()) { args.push_back("--proxy"); args.push_back(proxy); args.push_back("--noproxy"); args.push_back(""); }
        else if (noProxy) { args.push_back("--noproxy"); args.push_back("*"); }
        std::string secret;   // "Name: value" lines for the header file (see the note at the top)
        for (const auto &[k, v] : headers) {
            if (isSecretHeader(k)) { secret += k + ": " + v + "\n"; continue; }
            args.push_back("-H"); args.push_back(k + ": " + v);
        }
        if (!secret.empty()) {
            headerFile = uniqueTmp("hdr");
            std::ofstream hf(headerFile, std::ios::binary | std::ios::trunc);
            hf << secret;
            hf.close();
            args.push_back("-H"); args.push_back("@" + headerFile);
        }
        if (!body.empty()) {
            bodyFile = uniqueTmp("body");
            std::ofstream bf(bodyFile, std::ios::binary); bf << body; bf.close();
            args.push_back("-H"); args.push_back("Content-Type: " + contentType);
            args.push_back("--data-binary"); args.push_back("@" + bodyFile);
        }
        args.push_back(url);
        if (observer_) observer_(args);

        std::string out;
        const int rc = ump::runProcess(curl_, args, [&](const std::string &l) { out += l; out += '\n'; },
                                       /*lowPriority=*/false);

        int status = 0;
        if (auto p = out.find("UMPSTATUS:"); p != std::string::npos)
            status = std::atoi(out.c_str() + p + 10);

        ump::HttpResponse r;
        r.status = status;
        { std::ifstream rf(respFile, std::ios::binary); std::ostringstream ss; ss << rf.rdbuf(); r.body = ss.str(); }
        std::error_code ec;
        std::filesystem::remove(respFile, ec);
        if (!bodyFile.empty()) std::filesystem::remove(bodyFile, ec);
        if (!headerFile.empty()) std::filesystem::remove(headerFile, ec);

        if (status == 0) return rc == ump::kStalledExitCode ? ump::SourceError::RateLimited : ump::SourceError::Network;
        return r;   // adapters map non-2xx themselves
    }
};

} // namespace umpgw
