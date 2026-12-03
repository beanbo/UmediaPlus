#pragma once
// Keep-alive HTTPS for CurlHttpClient (perf audit P8, 03.11.2026): WinHTTP — part of Windows, Schannel like
// the system curl.exe — instead of one curl.exe process per request. Every InnerTube call (YouTube Music,
// the YouTube tab) and every Open-Meteo call used to pay a process start and a fresh TCP + TLS handshake;
// a WinHTTP session keeps its connections open and reuses them.
//
// It reproduces how the curl client sends a request (CurlHttpClient.h attempt()):
//   * the route: an explicit proxy for EVERY host (`--proxy X --noproxy ""`), or direct (`--noproxy "*"`), or —
//     neither given — curl's own environment rules: <scheme>_proxy, then all_proxy, unless no_proxy names the
//     host (curlEnvProxyFor below). WinHTTP speaks to http:// proxies only; a socks/https proxy or one with
//     credentials is left to curl.exe (CurlHttpClient falls back per request);
//   * timeouts: 10 s to connect, the whole request capped at maxSec (curl --connect-timeout 10 --max-time);
//   * compressed answers: "Accept-Encoding: deflate, gzip" (what curl --compressed sends) and the answer
//     inflated with zlib here (server/Gunzip.h). NOT WinHTTP's own WINHTTP_OPTION_DECOMPRESSION: on a
//     synchronous handle it fails every chunked gzip answer (WinHttpReadData -> 12019, an empty body;
//     found 03.11.2026 against Open-Meteo, tests/test_curlhttp.cpp keeps that case);
//   * no redirects followed (curl without -L), no cookies stored or replayed between requests (curl without
//     -b/-c; a signed-in request carries its own Cookie header), no automatic authentication;
//   * the caller's headers as given; "Accept: */*" and a User-Agent only when the caller set none (curl's
//     defaults); Content-Type with a body;
//   * an HTTP status = an answer (an error status included; a body cut short by the time cap is returned as
//     far as it came, as curl -o + -w %{http_code} did); no status at all = SourceError::Network.
// Credentials never touch a command line or a temp file: nothing is spawned.
#include "Gunzip.h"
#include "ports/IHttpClient.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace umpgw {

// ---- curl's proxy rules (pure; unit-tested) ---------------------------------------------------------

inline std::string httpLowerAscii(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// scheme://[user@]host[:port]/… -> lower-case scheme and host (IPv6 without brackets). False when unparsable.
inline bool httpUrlSchemeHost(const std::string &url, std::string &scheme, std::string &host) {
    const std::size_t sep = url.find("://");
    if (sep == std::string::npos || sep == 0) return false;
    scheme = httpLowerAscii(url.substr(0, sep));
    std::size_t start = sep + 3;
    std::size_t end = url.find_first_of("/?#", start);
    std::string auth = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (const std::size_t at = auth.rfind('@'); at != std::string::npos) auth.erase(0, at + 1);
    if (!auth.empty() && auth.front() == '[') {
        const std::size_t rb = auth.find(']');
        if (rb == std::string::npos) return false;
        host = auth.substr(1, rb - 1);
    } else {
        host = auth.substr(0, auth.find(':'));
    }
    host = httpLowerAscii(host);
    return !host.empty();
}

// curl's no_proxy: "*" alone = every host; else a list separated by commas (and blanks), each entry naming
// the host itself or any name under it ("example.com" and ".example.com" alike), or an IPv4 address / CIDR.
inline bool curlNoProxyMatches(const std::string &hostIn, const std::string &list) {
    const std::string host = httpLowerAscii(hostIn);
    auto ipv4 = [](const std::string &s, unsigned long &v) {
        unsigned long parts[4];
        int n = 0;
        std::size_t i = 0;
        while (n < 4) {
            if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
            unsigned long x = 0;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
                x = x * 10 + static_cast<unsigned long>(s[i] - '0');
                if (x > 255) return false;
                ++i;
            }
            parts[n++] = x;
            if (n < 4) {
                if (i >= s.size() || s[i] != '.') return false;
                ++i;
            }
        }
        if (i != s.size()) return false;
        v = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
        return true;
    };
    std::size_t p = 0;
    while (p <= list.size()) {
        std::size_t e = list.find(',', p);
        if (e == std::string::npos) e = list.size();
        std::string item = list.substr(p, e - p);
        p = e + 1;
        item.erase(0, item.find_first_not_of(" \t"));
        const std::size_t last = item.find_last_not_of(" \t");
        item.erase(last == std::string::npos ? 0 : last + 1);
        if (item.empty()) continue;
        if (item == "*") return list.find_first_not_of(" \t*") == std::string::npos;   // "*" only counts alone
        item = httpLowerAscii(item);
        if (!item.empty() && item.front() == '[' && item.back() == ']') item = item.substr(1, item.size() - 2);
        unsigned long h = 0, net = 0;
        if (const std::size_t slash = item.find('/'); slash != std::string::npos) {   // CIDR
            int bits = -1;
            try { bits = std::stoi(item.substr(slash + 1)); } catch (...) {}
            if (bits >= 0 && bits <= 32 && ipv4(item.substr(0, slash), net) && ipv4(host, h)) {
                const unsigned long mask = bits == 0 ? 0UL : (0xFFFFFFFFUL << (32 - bits)) & 0xFFFFFFFFUL;
                if ((h & mask) == (net & mask)) return true;
            }
            continue;
        }
        if (item.front() == '.') item.erase(0, 1);
        if (host == item) return true;
        if (host.size() > item.size() && host.compare(host.size() - item.size(), item.size(), item) == 0
            && host[host.size() - item.size() - 1] == '.')
            return true;
    }
    return false;
}

// The proxy curl takes from the environment for `url` when it is given no --proxy: <scheme>_proxy (Windows
// variable names are case-blind), else all_proxy; none if no_proxy names the host. "" = direct.
inline std::string curlEnvProxyFor(const std::string &url,
                                   const std::function<std::string(const char *)> &env = nullptr) {
    auto get = [&](const char *k) -> std::string {
        if (env) return env(k);
        const char *v = std::getenv(k);
        return v ? std::string(v) : std::string();
    };
    std::string scheme, host;
    if (!httpUrlSchemeHost(url, scheme, host)) return {};
    std::string upper = scheme + "_PROXY";
    for (char &c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    std::string proxy = get((scheme + "_proxy").c_str());
    if (proxy.empty()) proxy = get(upper.c_str());
    if (proxy.empty()) proxy = get("all_proxy");
    if (proxy.empty()) proxy = get("ALL_PROXY");
    if (proxy.empty()) return {};
    std::string np = get("no_proxy");
    if (np.empty()) np = get("NO_PROXY");
    if (!np.empty() && curlNoProxyMatches(host, np)) return {};
    return proxy;
}

// A proxy WinHTTP can use as curl would: http://host[:port] or host[:port], no credentials. hostPort gets
// "host:port" (curl's default proxy port is 1080). False for socks / https proxies and user:pass@ — those
// requests stay with curl.exe.
inline bool winHttpProxyServer(const std::string &proxy, std::string &hostPort) {
    std::string p = proxy;
    if (const std::size_t sep = p.find("://"); sep != std::string::npos) {
        if (httpLowerAscii(p.substr(0, sep)) != "http") return false;
        p.erase(0, sep + 3);
    }
    if (const std::size_t slash = p.find('/'); slash != std::string::npos) p.erase(slash);
    if (p.empty() || p.find('@') != std::string::npos) return false;
    const bool v6 = p.front() == '[';
    const std::size_t colon = v6 ? p.find("]:") : p.rfind(':');
    if (v6 && p.find(']') == std::string::npos) return false;
    hostPort = (colon == std::string::npos) ? p + ":1080" : p;
    return true;
}

// WinHTTP sends a loopback target (localhost, 127.0.0.0/8, ::1) direct whatever proxy it is given — measured
// 03.11.2026, bypass list "<-loopback>" or not. curl with --proxy sent it through. True = a proxied request to
// `url` must stay with curl to go where curl sent it (the gateway's InnerTube/Open-Meteo calls never are).
inline bool winHttpSkipsProxyFor(const std::string &url) {
    std::string scheme, host;
    if (!httpUrlSchemeHost(url, scheme, host)) return false;
    return host == "localhost" || host == "::1" || host.rfind("127.", 0) == 0;
}

#ifdef _WIN32

class WinHttpTransport {
public:
    explicit WinHttpTransport(int connectSec = 10) : connectMs_(connectSec * 1000) {}
    WinHttpTransport(const WinHttpTransport &) = delete;
    WinHttpTransport &operator=(const WinHttpTransport &) = delete;
    ~WinHttpTransport() {
        for (auto &kv : sessions_)
            if (kv.second) WinHttpCloseHandle(kv.second);
    }

    // One request; proxyHostPort "" = direct (from winHttpProxyServer otherwise). Network = no HTTP answer.
    ump::Result<ump::HttpResponse> send(const std::string &method, const std::string &url, const ump::HttpHeaders &headers,
                                        const std::string &body, const std::string &contentType,
                                        const std::string &proxyHostPort, int maxSec) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(std::max(1, maxSec));
        // A keep-alive connection the server closed meanwhile fails at once with CONNECTION_ERROR before any
        // answer: that one is tried again (a fresh connection), once. curl never reused, so never needed it.
        for (int attempt = 0;; ++attempt) {
            DWORD err = 0;
            auto r = once(method, url, headers, body, contentType, proxyHostPort, deadline, err);
            if (r || attempt > 0 || err != ERROR_WINHTTP_CONNECTION_ERROR || std::chrono::steady_clock::now() >= deadline)
                return r;
            ++retries_;
        }
    }

    // Requests sent, and stale kept-alive connections retried (tests, diagnostics).
    long long requests() const { return requests_.load(); }
    long long retries() const { return retries_.load(); }

private:
    static std::wstring widen(const std::string &s, UINT cp = CP_UTF8) {
        if (s.empty()) return {};
        const int n = MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }
    // Header text byte for byte (curl sent the bytes it was given; WinHTTP narrows header text back to bytes).
    static std::wstring bytesToWide(const std::string &s) {
        std::wstring w;
        w.reserve(s.size());
        for (unsigned char c : s) w.push_back(static_cast<wchar_t>(c));
        return w;
    }

    HINTERNET session(const std::string &proxy) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = sessions_.find(proxy);
        if (it != sessions_.end()) return it->second;
        // No agent here: the User-Agent is a request header (the caller's, or curl's default).
        // No bypass list: every host through the proxy (curl --noproxy ""). Except loopback, which WinHTTP never
        // proxies (winHttpSkipsProxyFor): CurlHttpClient leaves such requests to curl.exe.
        HINTERNET s = proxy.empty()
                          ? WinHttpOpen(nullptr, WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)
                          : WinHttpOpen(nullptr, WINHTTP_ACCESS_TYPE_NAMED_PROXY, widen(proxy).c_str(),
                                        WINHTTP_NO_PROXY_BYPASS, 0);
        if (s) sessions_[proxy] = s;
        return s;
    }

    struct Handle {
        HINTERNET h = nullptr;
        ~Handle() { if (h) WinHttpCloseHandle(h); }
    };

    ump::Result<ump::HttpResponse> once(const std::string &method, const std::string &url, const ump::HttpHeaders &headers,
                                        const std::string &body, const std::string &contentType,
                                        const std::string &proxy, std::chrono::steady_clock::time_point deadline,
                                        DWORD &err) {
        auto leftMs = [&] {
            const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     deadline - std::chrono::steady_clock::now()).count();
            return static_cast<int>(std::clamp(ms, 1LL, 3600 * 1000LL));
        };
        const std::wstring wurl = widen(url);
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        uc.dwSchemeLength = uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (wurl.empty() || !WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)
            || (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS)) {
            err = GetLastError();
            return ump::SourceError::Network;
        }
        const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
        std::wstring target = std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) + std::wstring(uc.lpszExtraInfo, uc.dwExtraInfoLength);
        if (const std::size_t hash = target.find(L'#'); hash != std::wstring::npos) target.erase(hash);   // never sent
        if (target.empty() || target.front() != L'/') target.insert(0, L"/");

        HINTERNET s = session(proxy);
        if (!s) { err = GetLastError(); return ump::SourceError::Network; }
        Handle c{WinHttpConnect(s, host.c_str(), uc.nPort, 0)};
        if (!c.h) { err = GetLastError(); return ump::SourceError::Network; }
        Handle r{WinHttpOpenRequest(c.h, widen(method).c_str(), target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)};
        if (!r.h) { err = GetLastError(); return ump::SourceError::Network; }

        DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
        WinHttpSetOption(r.h, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off));
        const int left = leftMs();
        WinHttpSetTimeouts(r.h, std::min(connectMs_, left), std::min(connectMs_, left), left, left);

        std::wstring hdrs;
        bool hasAccept = false, hasAgent = false, hasEncoding = false;
        for (const auto &[k, v] : headers) {
            const std::string lk = httpLowerAscii(k);
            hasAccept = hasAccept || lk == "accept";
            hasAgent = hasAgent || lk == "user-agent";
            hasEncoding = hasEncoding || lk == "accept-encoding";
            hdrs += bytesToWide(k) + L": " + bytesToWide(v) + L"\r\n";
        }
        if (!hasAccept) hdrs += L"Accept: */*\r\n";
        if (!hasAgent) hdrs += L"User-Agent: UmediaPlus-gateway\r\n";
        if (!hasEncoding && ump::haveGunzip()) hdrs += L"Accept-Encoding: deflate, gzip\r\n";   // curl --compressed
        if (!body.empty()) hdrs += L"Content-Type: " + bytesToWide(contentType) + L"\r\n";
        // ADD: WinHTTP itself adds no Accept and (no session agent) no User-Agent, so nothing doubles up.
        if (!WinHttpAddRequestHeaders(r.h, hdrs.c_str(), static_cast<DWORD>(-1L), WINHTTP_ADDREQ_FLAG_ADD)) {
            err = GetLastError();
            return ump::SourceError::Network;
        }
        ++requests_;
        if (!WinHttpSendRequest(r.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char *>(body.data()),
                                static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0)
            || !WinHttpReceiveResponse(r.h, nullptr)) {
            err = GetLastError();
            return ump::SourceError::Network;
        }
        DWORD status = 0, size = sizeof(status);
        if (!WinHttpQueryHeaders(r.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                 &status, &size, WINHTTP_NO_HEADER_INDEX)
            || status == 0) {
            err = GetLastError();
            return ump::SourceError::Network;
        }
        ump::HttpResponse resp;
        resp.status = static_cast<int>(status);
        std::vector<char> buf(64 * 1024);
        for (;;) {
            if (std::chrono::steady_clock::now() >= deadline) break;   // --max-time: what came so far
            DWORD got = 0;
            if (!WinHttpReadData(r.h, buf.data(), static_cast<DWORD>(buf.size()), &got) || got == 0) break;
            resp.body.append(buf.data(), got);
        }
        // Content-Encoding: gzip / deflate -> the plain body, as curl --compressed handed it over. A body that
        // does not inflate (cut short by the time cap, corrupt) comes back empty, as curl's failed decode did.
        std::wstring encW(64, L'\0');
        DWORD encSize = static_cast<DWORD>(encW.size() * sizeof(wchar_t));
        if (!resp.body.empty()
            && WinHttpQueryHeaders(r.h, WINHTTP_QUERY_CONTENT_ENCODING, WINHTTP_HEADER_NAME_BY_INDEX, encW.data(), &encSize,
                                   WINHTTP_NO_HEADER_INDEX)) {
            encW.resize(encSize / sizeof(wchar_t));
            std::string enc;
            for (wchar_t ch : encW)
                if (ch != L' ' && ch != L'\t') enc.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch & 0x7F))));
            if (enc == "gzip" || enc == "x-gzip" || enc == "deflate") {
                std::string plain;
                if (ump::gunzipBody(resp.body, plain) || (enc == "deflate" && inflateRawBody(resp.body, plain)))
                    resp.body.swap(plain);
                else
                    resp.body.clear();
            }
        }
        return resp;   // callers map non-2xx themselves
    }

    // "Content-Encoding: deflate" sent as a bare deflate stream (no zlib header) — curl accepts both forms.
    static bool inflateRawBody(const std::string &in, std::string &out) {
#ifdef UMP_HAVE_ZLIB
        z_stream zs{};
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
        zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.data()));
        zs.avail_in = static_cast<uInt>(in.size());
        std::string res;
        char tmp[1 << 15];
        int rc = Z_OK;
        do {
            zs.next_out = reinterpret_cast<Bytef *>(tmp);
            zs.avail_out = sizeof tmp;
            rc = inflate(&zs, Z_NO_FLUSH);
            if (rc != Z_OK && rc != Z_STREAM_END) break;
            res.append(tmp, sizeof tmp - zs.avail_out);
            if (res.size() > (size_t(64) << 20)) { rc = Z_MEM_ERROR; break; }
        } while (rc != Z_STREAM_END && (zs.avail_in > 0 || zs.avail_out == 0));
        inflateEnd(&zs);
        if (rc != Z_STREAM_END) return false;
        out.swap(res);
        return true;
#else
        (void)in; (void)out;
        return false;
#endif
    }

    int connectMs_;
    std::mutex mu_;
    std::map<std::string, HINTERNET> sessions_;
    std::atomic<long long> requests_{0}, retries_{0};
};

#endif  // _WIN32

}  // namespace umpgw
