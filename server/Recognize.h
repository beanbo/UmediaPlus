#pragma once
// Digital-stream song recognition («Что за песня играет в этом фильме?»).
//
//   POST /api/recognize
//     body: {url, audioUrl?, id?, s?, e?, posMs, userAgent?, referer?, audioTrack?}
//     -> 200 {ok: true, found: true, title, artist, album, year, genre, cover, shazamUrl, query,
//             ytMusicRef?, ytMusicTitle?, ytMusicPoster?}
//     -> 200 {ok: true, found: false}
//     -> 400 / 429 / 502 / 503 {ok: false, error: "..."}
//
// Pure C++20, Qt-free, unit-testable (tests/test_recognize.cpp). Delegates audio decoding +
// Shazam fingerprinting to tools/recognize_song.py (PyAV + shazamio, zero room noise) via an
// injected Runner callback so tests run offline without touching Shazam or PyAV.
#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace umpgw {

using RecJson = nlohmann::json;

struct RecognizeRequest {
    std::string url;
    std::string audioUrl;
    std::string id;
    int s = 0;
    int e = 0;
    long long posMs = 0;
    std::string userAgent;
    std::string referer;
    int audioTrack = 0;
};

struct MusicMatch {
    std::string ref;
    std::string title;
    std::string poster;
};

// Only allow http(s) URLs without control characters from external callers (never arbitrary disk paths).
inline bool isAllowedRecognizeUrl(const std::string &u) {
    if (u.rfind("http://", 0) != 0 && u.rfind("https://", 0) != 0) return false;
    for (unsigned char c : u) {
        if (c < 0x20 || c == 0x7F) return false;
    }
    return u.size() <= 4096;
}

inline std::string recognizePercentDecode(const std::string &s) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
            out += static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

// Safely resolve a gateway-served `/local/<rel>` or `/prepared/<rel>` HTTP URL back to its local
// filesystem path so PyAV reads straight off disk instead of looping through HTTP. Rejects any
// traversal (`..`), NUL byte, or drive prefix. Returns empty string if not a local route or missing.
inline std::string resolveGatewayLocalUrl(const std::string &u,
                                          const std::string &localRoot,
                                          const std::string &preparedRoot) {
    if (!isAllowedRecognizeUrl(u)) return {};
    const size_t schemeEnd = u.find("://");
    const size_t pathStart = u.find('/', schemeEnd + 3);
    if (pathStart == std::string::npos) return {};
    size_t pathEnd = u.find_first_of("?#", pathStart);
    const std::string rawPath = u.substr(pathStart, pathEnd == std::string::npos ? std::string::npos : pathEnd - pathStart);

    auto tryRoot = [](const std::string &relEncoded, const std::string &root) -> std::string {
        if (root.empty() || relEncoded.empty()) return {};
        const std::string decoded = recognizePercentDecode(relEncoded);
        if (decoded.empty() || decoded.find('\0') != std::string::npos) return {};
        // Reject drive letters, leading slashes, or ".." path segments.
        if (decoded[0] == '/' || decoded[0] == '\\' || (decoded.size() >= 2 && decoded[1] == ':')) return {};
        std::filesystem::path rel;
        size_t i = 0;
        while (i < decoded.size()) {
            size_t j = decoded.find_first_of("/\\", i);
            const std::string seg = decoded.substr(i, j == std::string::npos ? std::string::npos : j - i);
            if (seg == "..") return {};
            if (!seg.empty() && seg != ".") rel /= std::filesystem::path(seg);
            if (j == std::string::npos) break;
            i = j + 1;
        }
        if (rel.empty()) return {};
        const std::filesystem::path full = std::filesystem::path(root) / rel;
        std::error_code ec;
        if (std::filesystem::is_regular_file(full, ec)) return full.string();
        return {};
    };

    if (rawPath.rfind("/local/", 0) == 0)
        return tryRoot(rawPath.substr(7), localRoot);
    if (rawPath.rfind("/conv/", 0) == 0)
        return tryRoot(rawPath.substr(6), preparedRoot);
    if (rawPath.rfind("/prepared/", 0) == 0)
        return tryRoot(rawPath.substr(10), preparedRoot);
    return {};
}

// Parse the last JSON object line emitted by tools/recognize_song.py (ignoring any libav warnings).
inline RecJson parseRecognizeOutput(const std::string &output) {
    size_t end = output.size();
    while (end > 0) {
        size_t start = output.rfind('\n', end - 1);
        const size_t lineStart = (start == std::string::npos) ? 0 : start + 1;
        std::string line = output.substr(lineStart, end - lineStart);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        size_t first = 0;
        while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) ++first;
        if (first < line.size() && line[first] == '{') {
            RecJson j = RecJson::parse(line.substr(first), nullptr, false);
            if (j.is_object()) return j;
        }
        if (start == std::string::npos) break;
        end = start;
    }
    return RecJson();
}

class RecognizeService {
public:
    using Runner = std::function<RecJson(const std::string &src, long long posMs,
                                         const std::string &ua, const std::string &referer, int audioTrack)>;
    using PreparedLookup = std::function<std::string(const std::string &id, int s, int e)>;
    using MusicEnricher = std::function<MusicMatch(const std::string &query)>;
    using ProxyImgFn = std::function<std::string(const std::string &url)>;

    RecognizeService(Runner runner,
                     std::string localRoot = {},
                     std::string preparedRoot = {},
                     PreparedLookup preparedLookup = {},
                     MusicEnricher musicEnricher = {},
                     ProxyImgFn proxyImg = {})
        : runner_(std::move(runner)),
          localRoot_(std::move(localRoot)),
          preparedRoot_(std::move(preparedRoot)),
          preparedLookup_(std::move(preparedLookup)),
          musicEnricher_(std::move(musicEnricher)),
          proxyImg_(std::move(proxyImg)) {}

    std::pair<int, RecJson> recognize(const RecognizeRequest &req) {
        if (!runner_) {
            return {503, {{"ok", false}, {"error", "Распознавание треков не настроено на шлюзе"}}};
        }

        // Choose best source:
        // 1. Separate audio stream (e.g. YouTube &av=1 m4a — tiny & fast)
        // 2. Local prepared copy on PC disk (if id/s/e matches)
        // 3. Gateway /local or /prepared URL mapped directly to disk
        // 4. Remote HTTP(S) stream URL
        std::string src;
        std::string cacheId;
        if (!req.audioUrl.empty()) {
            if (!isAllowedRecognizeUrl(req.audioUrl))
                return {400, {{"ok", false}, {"error", "Некорректный audioUrl"}}};
            src = req.audioUrl;
            cacheId = !req.id.empty() ? (req.id + ":" + std::to_string(req.s) + ":" + std::to_string(req.e)) : req.audioUrl;
        } else {
            if (preparedLookup_ && !req.id.empty()) {
                const std::string p = preparedLookup_(req.id, req.s, req.e);
                if (!p.empty()) {
                    src = p;
                    cacheId = req.id + ":" + std::to_string(req.s) + ":" + std::to_string(req.e);
                }
            }
            if (src.empty()) {
                if (!isAllowedRecognizeUrl(req.url))
                    return {400, {{"ok", false}, {"error", "Нужен http(s) URL потока или id записи"}}};
                const std::string local = resolveGatewayLocalUrl(req.url, localRoot_, preparedRoot_);
                src = local.empty() ? req.url : local;
                cacheId = !req.id.empty() ? (req.id + ":" + std::to_string(req.s) + ":" + std::to_string(req.e)) : src;
            }
        }

        const long long posMs = std::max<long long>(0, req.posMs);
        const std::string cacheKey = cacheId + "|" + std::to_string(posMs / 15000) + "|" + std::to_string(req.audioTrack);
        const long long now = nowMs();
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = cache_.find(cacheKey);
            if (it != cache_.end() && now - it->second.atMs < kCacheTtlMs) {
                return {200, it->second.body};
            }
        }

        bool expected = false;
        if (!busy_.compare_exchange_strong(expected, true)) {
            return {429, {{"ok", false}, {"error", "Уже распознаю трек, подождите секунду…"}}};
        }
        struct BusyGuard {
            std::atomic<bool> &flag;
            ~BusyGuard() { flag.store(false); }
        } guard{busy_};

        RecJson res = runner_(src, posMs, req.userAgent, req.referer, std::max(0, req.audioTrack));
        if (!res.is_object() || !res.value("ok", false)) {
            const std::string err = (res.is_object() && res.contains("error") && res["error"].is_string())
                                        ? res["error"].get<std::string>()
                                        : std::string("Не удалось распознать аудиопоток");
            return {502, {{"ok", false}, {"error", err}}};
        }

        if (res.value("found", false)) {
            // Proxy cover art via gateway /api/img so desktop Qt without OpenSSL renders it cleanly too.
            if (proxyImg_ && res.contains("cover") && res["cover"].is_string()) {
                const std::string c = res["cover"].get<std::string>();
                if (c.rfind("https://", 0) == 0 || c.rfind("http://", 0) == 0)
                    res["cover"] = proxyImg_(c);
            }
            // Enrich with a direct YouTube Music card for instant "Open in Music" / "Save to Моё".
            if (musicEnricher_) {
                const std::string q = res.value("query", std::string());
                if (!q.empty()) {
                    const MusicMatch m = musicEnricher_(q);
                    if (!m.ref.empty()) {
                        res["ytMusicRef"] = m.ref;
                        res["ytMusicTitle"] = m.title;
                        if (!m.poster.empty()) {
                            res["ytMusicPoster"] = m.poster;
                            if (res.value("cover", std::string()).empty()) res["cover"] = m.poster;
                        }
                    }
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            if (cache_.size() >= kMaxCache) {
                auto oldest = cache_.begin();
                for (auto it = cache_.begin(); it != cache_.end(); ++it)
                    if (it->second.atMs < oldest->second.atMs) oldest = it;
                cache_.erase(oldest);
            }
            cache_[cacheKey] = {res, nowMs()};
        }
        return {200, std::move(res)};
    }

    static constexpr long long kCacheTtlMs = 10LL * 60 * 1000;
    static constexpr size_t    kMaxCache   = 128;

private:
    struct CacheEntry {
        RecJson body;
        long long atMs = 0;
    };

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    Runner runner_;
    std::string localRoot_;
    std::string preparedRoot_;
    PreparedLookup preparedLookup_;
    MusicEnricher musicEnricher_;
    ProxyImgFn proxyImg_;
    std::atomic<bool> busy_{false};
    std::mutex mu_;
    std::map<std::string, CacheEntry> cache_;
};

inline void registerRecognizeRoutes(httplib::Server &server, RecognizeService &svc,
                                    std::function<void(httplib::Response &, const RecJson &, int)> send) {
    server.Post("/api/recognize", [&svc, send](const httplib::Request &req, httplib::Response &res) {
        const RecJson j = RecJson::parse(req.body, nullptr, false);
        if (!j.is_object()) {
            send(res, {{"ok", false}, {"error", "Ожидается JSON"}}, 400);
            return;
        }
        RecognizeRequest r;
        if (j.contains("url") && j["url"].is_string()) r.url = j["url"].get<std::string>();
        if (j.contains("audioUrl") && j["audioUrl"].is_string()) r.audioUrl = j["audioUrl"].get<std::string>();
        if (j.contains("id") && j["id"].is_string()) r.id = j["id"].get<std::string>();
        if (j.contains("s") && j["s"].is_number_integer()) r.s = j["s"].get<int>();
        if (j.contains("e") && j["e"].is_number_integer()) r.e = j["e"].get<int>();
        if (j.contains("posMs") && j["posMs"].is_number()) r.posMs = j["posMs"].get<long long>();
        if (j.contains("userAgent") && j["userAgent"].is_string()) r.userAgent = j["userAgent"].get<std::string>();
        if (j.contains("referer") && j["referer"].is_string()) r.referer = j["referer"].get<std::string>();
        if (j.contains("audioTrack") && j["audioTrack"].is_number_integer()) r.audioTrack = j["audioTrack"].get<int>();
        auto [st, body] = svc.recognize(r);
        send(res, body, st);
    });
}

} // namespace umpgw
