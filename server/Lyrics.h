#pragma once
// Synchronized lyrics (karaoke) lookup for MusicPlayerScreen (LRCLIB).
//
//   GET /api/lyrics?title=...&artist=...&album=...&duration=...
//     -> 200 {found, synced, instrumental, trackName, artistName, albumName, durationSec,
//             source: "lrclib", lines: [{ms, text}, ...], plain}
//
// Pure C++20, Qt-free, unit-testable (tests/test_lyrics.cpp). Uses ump::IHttpClient (CurlHttpClient
// in the gateway — LRCLIB is https-only and requires no API key). UMP_LRCLIB_URL overrides the base
// URL for offline tests.
#include "ports/IHttpClient.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace umpgw {

using LyricsJson = nlohmann::json;

struct LyricLine {
    int ms = 0;
    std::string text;
};

struct LyricsQuery {
    std::string title;
    std::string artist;
    std::string album;
    int durationSec = 0;
};

inline std::string lyricsTrim(const std::string &s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

inline std::string lyricsUrlEncode(const std::string &s) {
    static const char *kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else if (c == ' ') {
            out += "%20";
        } else {
            out += '%';
            out += kHex[(c >> 4) & 0xF];
            out += kHex[c & 0xF];
        }
    }
    return out;
}

// Lowercase ASCII + UTF-8 Russian Cyrillic (А-Я -> а-я, Ё -> е, ё -> е).
inline std::string lyricsFoldLower(const std::string &raw) {
    std::string low;
    low.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) {
            low += static_cast<char>(std::tolower(c));
        } else if (c == 0xD0 && i + 1 < raw.size()) {
            const unsigned char n = static_cast<unsigned char>(raw[i + 1]);
            if (n >= 0x90 && n <= 0x9F) {        // А-П -> а-п
                low += '\xD0';
                low += static_cast<char>(n + 0x20);
                ++i;
            } else if (n >= 0xA0 && n <= 0xAF) { // Р-Я -> р-я
                low += '\xD1';
                low += static_cast<char>(n - 0x20);
                ++i;
            } else if (n == 0x81) {              // Ё -> е
                low += '\xD0';
                low += '\xB5';
                ++i;
            } else {
                low += static_cast<char>(c);
            }
        } else if (c == 0xD1 && i + 1 < raw.size()) {
            const unsigned char n = static_cast<unsigned char>(raw[i + 1]);
            if (n == 0x91) {                     // ё -> е
                low += '\xD0';
                low += '\xB5';
                ++i;
            } else {
                low += static_cast<char>(c);
                low += static_cast<char>(n);
                ++i;
            }
        } else {
            low += static_cast<char>(c);
        }
    }
    return low;
}

inline std::vector<std::string> lyricsTokens(const std::string &s) {
    const std::string low = lyricsFoldLower(s);
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    };
    for (size_t i = 0; i < low.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(low[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) cur += static_cast<char>(c);
            else flush();
        } else if (c == 0xD0 || c == 0xD1) {
            // Cyrillic two-byte letters
            if (i + 1 < low.size()) {
                cur += static_cast<char>(c);
                cur += low[++i];
            }
        } else if (c >= 0xC2) {
            // Other multibyte UTF-8 letters (accented Latin etc.) — skip punctuation range U+2000..U+206F (E2 80 xx)
            if (c == 0xE2 && i + 2 < low.size() && static_cast<unsigned char>(low[i + 1]) == 0x80) {
                flush();
                i += 2;
            } else {
                size_t len = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
                if (i + len <= low.size()) {
                    cur.append(low, i, len);
                    i += len - 1;
                }
            }
        } else {
            flush();
        }
    }
    flush();
    return out;
}

inline bool isLyricsNoiseTag(const std::string &insideLower) {
    static const char *kNoise[] = {
        "official", "video", "audio", "lyric", "lyrics", "visualizer", "hd", "hq", "4k",
        "remaster", "remastered", "radio edit", "single version", "album version", "explicit",
        "clean", "feat", "ft.", "ft ", "featuring", "prod.", "prod ", "клип", "премьера",
        "официальн", "текст", "аудио", "караоке", "karaoke", "music video", "full", "mv"
    };
    for (const char *k : kNoise) {
        if (insideLower.find(k) != std::string::npos) return true;
    }
    // Pure 4-digit year like "(2011)" or "(1975)"
    const std::string t = lyricsTrim(insideLower);
    if (t.size() == 4 && std::all_of(t.begin(), t.end(), [](unsigned char c) { return std::isdigit(c); }))
        return true;
    return false;
}

// Strip YouTube / streaming clutter from track title, artist, album so LRCLIB matches reliably.
inline LyricsQuery cleanLyricsMeta(const LyricsQuery &raw) {
    LyricsQuery q = raw;
    q.title = lyricsTrim(q.title);
    q.artist = lyricsTrim(q.artist);
    q.album = lyricsTrim(q.album);

    // Strip guillemets from album («Abbey Road» -> Abbey Road)
    auto stripGuillemets = [](std::string s) {
        s = lyricsTrim(s);
        if (s.size() >= 4 && s.rfind("\xC2\xAB", 0) == 0 && s.substr(s.size() - 2) == "\xC2\xBB")
            s = lyricsTrim(s.substr(2, s.size() - 4));
        return s;
    };
    q.album = stripGuillemets(q.album);

    // Strip YouTube Music auto-channel suffix " - Topic" / " — Topic"
    auto stripSuffix = [](std::string &s, const std::string &suf) {
        const std::string low = lyricsFoldLower(s);
        const std::string lsuf = lyricsFoldLower(suf);
        if (low.size() > lsuf.size() && low.compare(low.size() - lsuf.size(), lsuf.size(), lsuf) == 0)
            s = lyricsTrim(s.substr(0, s.size() - suf.size()));
    };
    stripSuffix(q.artist, " - topic");
    stripSuffix(q.artist, " \xE2\x80\x94 topic");
    stripSuffix(q.artist, " \xE2\x80\x93 topic");
    stripSuffix(q.artist, " vevo");

    // If artist is empty and title has "Artist - Track" / "Artist — Track" / "Artist – Track", split it.
    if (q.artist.empty()) {
        static const char *kSeps[] = {" \xE2\x80\x94 ", " \xE2\x80\x93 ", " - "};
        for (const char *sep : kSeps) {
            const size_t p = q.title.find(sep);
            if (p != std::string::npos && p > 0 && p + std::strlen(sep) < q.title.size()) {
                q.artist = lyricsTrim(q.title.substr(0, p));
                q.title = lyricsTrim(q.title.substr(p + std::strlen(sep)));
                break;
            }
        }
    }

    // Strip trailing or embedded noise brackets (...) and [...] from title
    auto stripNoiseBrackets = [](std::string s) {
        std::string out;
        out.reserve(s.size());
        size_t i = 0;
        while (i < s.size()) {
            const char c = s[i];
            if (c == '(' || c == '[') {
                const char close = (c == '(') ? ')' : ']';
                const size_t end = s.find(close, i + 1);
                if (end != std::string::npos) {
                    const std::string inner = lyricsFoldLower(s.substr(i + 1, end - i - 1));
                    if (isLyricsNoiseTag(inner)) {
                        i = end + 1;
                        continue;
                    }
                }
            }
            out += c;
            ++i;
        }
        // Collapse repeated spaces
        std::string collapsed;
        bool prevSpace = false;
        for (char c : out) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!prevSpace) collapsed += ' ';
                prevSpace = true;
            } else {
                collapsed += c;
                prevSpace = false;
            }
        }
        return lyricsTrim(collapsed);
    };
    const std::string cleaned = stripNoiseBrackets(q.title);
    if (!cleaned.empty()) q.title = cleaned;

    // Strip trailing "feat. ..." / "ft. ..." outside brackets
    {
        const std::string low = lyricsFoldLower(q.title);
        for (const char *marker : {" feat. ", " feat ", " ft. ", " ft "}) {
            const size_t p = low.find(marker);
            if (p != std::string::npos && p >= 2) {
                q.title = lyricsTrim(q.title.substr(0, p));
                break;
            }
        }
    }

    // If artist contains multiple artists separated by ", " or " & " or " feat. ", keep primary for strict matching
    // but leave full string in q.artist if short; strip "feat." tail on artist too.
    {
        const std::string low = lyricsFoldLower(q.artist);
        for (const char *marker : {" feat. ", " feat ", " ft. ", " ft "}) {
            const size_t p = low.find(marker);
            if (p != std::string::npos && p >= 2) {
                q.artist = lyricsTrim(q.artist.substr(0, p));
                break;
            }
        }
    }

    return q;
}

// Strip inline enhanced-LRC word timestamps like "<00:12.34>" from a line's text.
inline std::string stripInlineLrcTags(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '<') {
            const size_t end = s.find('>', i + 1);
            if (end != std::string::npos && end - i <= 14) {
                const std::string inner = s.substr(i + 1, end - i - 1);
                if (inner.find(':') != std::string::npos && !inner.empty()
                    && std::isdigit(static_cast<unsigned char>(inner[0]))) {
                    i = end + 1;
                    continue;
                }
            }
        }
        out += s[i++];
    }
    return lyricsTrim(out);
}

// Parse standard LRC text into sorted [{ms, text}] lines.
// Supports [mm:ss.xx], [mm:ss.xxx], [mm:ss], multiple timestamps per line, [offset:±ms], and skips metadata tags.
inline std::vector<LyricLine> parseLrc(const std::string &lrc) {
    std::vector<std::pair<int, std::string>> raw;
    int offsetMs = 0;

    std::istringstream iss(lrc);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = lyricsTrim(line);
        if (trimmed.empty()) continue;

        // Check [offset:...] metadata tag
        if (trimmed.size() > 9 && trimmed[0] == '[' && trimmed.back() == ']') {
            const std::string low = lyricsFoldLower(trimmed.substr(1, trimmed.size() - 2));
            if (low.rfind("offset:", 0) == 0) {
                offsetMs = std::atoi(low.c_str() + 7);
                continue;
            }
        }

        std::vector<int> stamps;
        size_t pos = 0;
        while (pos < trimmed.size() && trimmed[pos] == '[') {
            const size_t close = trimmed.find(']', pos + 1);
            if (close == std::string::npos) break;
            const std::string tag = trimmed.substr(pos + 1, close - pos - 1);
            const size_t colon = tag.find(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 >= tag.size()) break;
            bool ok = true;
            for (size_t k = 0; k < colon; ++k)
                if (!std::isdigit(static_cast<unsigned char>(tag[k]))) { ok = false; break; }
            if (!ok) break;
            const int mins = std::atoi(tag.substr(0, colon).c_str());
            const std::string rest = tag.substr(colon + 1);
            size_t dot = rest.find_first_of(".,");
            std::string secStr = (dot == std::string::npos) ? rest : rest.substr(0, dot);
            std::string fracStr = (dot == std::string::npos) ? std::string() : rest.substr(dot + 1);
            if (secStr.empty() || !std::all_of(secStr.begin(), secStr.end(),
                                               [](unsigned char c) { return std::isdigit(c); }))
                break;
            if (!fracStr.empty() && !std::all_of(fracStr.begin(), fracStr.end(),
                                                 [](unsigned char c) { return std::isdigit(c); }))
                break;
            const int secs = std::atoi(secStr.c_str());
            int fracMs = 0;
            if (!fracStr.empty()) {
                if (fracStr.size() == 1) fracMs = std::atoi(fracStr.c_str()) * 100;
                else if (fracStr.size() == 2) fracMs = std::atoi(fracStr.c_str()) * 10;
                else fracMs = std::atoi(fracStr.substr(0, 3).c_str());
            }
            stamps.push_back(mins * 60000 + secs * 1000 + fracMs);
            pos = close + 1;
        }
        if (stamps.empty()) continue;

        const std::string text = stripInlineLrcTags(trimmed.substr(pos));
        for (int ts : stamps) raw.emplace_back(ts, text);
    }

    if (raw.empty()) return {};

    // Apply LRC offset tag: positive offset means lyrics appear earlier.
    std::vector<LyricLine> sorted;
    sorted.reserve(raw.size());
    for (auto &[ts, txt] : raw)
        sorted.push_back({std::max(0, ts - offsetMs), std::move(txt)});

    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const LyricLine &a, const LyricLine &b) { return a.ms < b.ms; });

    // Trim leading/trailing empty lines and collapse consecutive empty break markers.
    std::vector<LyricLine> out;
    out.reserve(sorted.size());
    for (auto &l : sorted) {
        if (l.text.empty()) {
            if (out.empty() || out.back().text.empty()) continue;
        }
        out.push_back(std::move(l));
    }
    while (!out.empty() && out.back().text.empty()) out.pop_back();
    return out;
}

inline std::vector<std::string> parsePlainLyrics(const std::string &plain) {
    std::vector<std::string> out;
    std::istringstream iss(plain);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = lyricsTrim(line);
        if (t.empty()) {
            if (out.empty() || out.back().empty()) continue;
        }
        out.push_back(t);
    }
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

inline double tokenOverlapScore(const std::string &wanted, const std::string &candidate) {
    const auto wt = lyricsTokens(wanted);
    const auto ct = lyricsTokens(candidate);
    if (wt.empty() || ct.empty()) return 0.0;
    std::set<std::string> ws(wt.begin(), wt.end()), cs(ct.begin(), ct.end());
    int hit = 0;
    for (const auto &tok : ws) if (cs.count(tok)) ++hit;
    if (hit == 0) return 0.0;
    const double prec = double(hit) / double(cs.size());
    const double rec = double(hit) / double(ws.size());
    return (2.0 * prec * rec) / (prec + rec);   // F1
}

// Score and pick the best LRCLIB candidate from a JSON array. Returns empty object if none passes.
inline LyricsJson pickBestLyrics(const LyricsJson &arr, const LyricsQuery &q) {
    if (!arr.is_array() || arr.empty()) return LyricsJson();
    double bestScore = -1e9;
    const LyricsJson *best = nullptr;

    for (const auto &item : arr) {
        if (!item.is_object()) continue;
        const bool inst = item.value("instrumental", false);
        const std::string synced = (item.contains("syncedLyrics") && item["syncedLyrics"].is_string())
                                       ? item["syncedLyrics"].get<std::string>() : std::string();
        const std::string plain = (item.contains("plainLyrics") && item["plainLyrics"].is_string())
                                      ? item["plainLyrics"].get<std::string>() : std::string();
        const auto parsedSynced = synced.empty() ? std::vector<LyricLine>{} : parseLrc(synced);
        const auto parsedPlain = plain.empty() ? std::vector<std::string>{} : parsePlainLyrics(plain);
        const bool hasSynced = parsedSynced.size() >= 2;
        const bool hasPlain = !parsedPlain.empty();
        if (!hasSynced && !hasPlain && !inst) continue;

        const std::string cTrack = item.value("trackName", item.value("name", std::string()));
        const std::string cArtist = item.value("artistName", std::string());
        const double titleSim = tokenOverlapScore(q.title, cTrack);
        const double artistSim = q.artist.empty() ? 0.5 : tokenOverlapScore(q.artist, cArtist);

        // Require at least partial title match so we never return a completely unrelated track.
        if (titleSim < 0.35) continue;
        // When artist is known, reject completely unrelated artists unless title+duration match very tightly.
        const double cDur = item.contains("duration") && item["duration"].is_number()
                                ? item["duration"].get<double>() : 0.0;
        const double durDiff = (q.durationSec > 0 && cDur > 0) ? std::fabs(cDur - double(q.durationSec)) : -1.0;
        if (!q.artist.empty() && artistSim < 0.25 && !(titleSim >= 0.85 && durDiff >= 0 && durDiff <= 4.0))
            continue;

        double score = titleSim * 55.0 + artistSim * 40.0;
        if (hasSynced) score += 32.0;
        else if (hasPlain) score += 8.0;
        else if (inst) score += 4.0;

        if (durDiff >= 0) {
            if (durDiff <= 3.0) score += 38.0;
            else if (durDiff <= 8.0) score += 24.0;
            else if (durDiff <= 15.0) score += 10.0;
            else if (durDiff <= 25.0) score -= 5.0;
            else if (durDiff <= 50.0) score -= 32.0;
            else score -= 65.0;
        }

        if (!q.album.empty()) {
            const std::string cAlbum = item.value("albumName", std::string());
            score += tokenOverlapScore(q.album, cAlbum) * 10.0;
        }

        if (score > bestScore) {
            bestScore = score;
            best = &item;
        }
    }

    if (!best || bestScore < 25.0) return LyricsJson();
    return *best;
}

inline LyricsJson formatLyricsAnswer(const LyricsJson &item) {
    if (!item.is_object() || item.empty()) {
        return {{"found", false}, {"synced", false}, {"instrumental", false}, {"lines", LyricsJson::array()}};
    }
    const bool inst = item.value("instrumental", false);
    const std::string synced = (item.contains("syncedLyrics") && item["syncedLyrics"].is_string())
                                   ? item["syncedLyrics"].get<std::string>() : std::string();
    const std::string plain = (item.contains("plainLyrics") && item["plainLyrics"].is_string())
                                  ? item["plainLyrics"].get<std::string>() : std::string();
    const auto lrcLines = synced.empty() ? std::vector<LyricLine>{} : parseLrc(synced);
    const auto plainLines = plain.empty() ? std::vector<std::string>{} : parsePlainLyrics(plain);

    LyricsJson lines = LyricsJson::array();
    bool isSynced = false;
    if (lrcLines.size() >= 2) {
        isSynced = true;
        for (const auto &l : lrcLines)
            lines.push_back({{"ms", l.ms}, {"text", l.text}});
    } else if (!plainLines.empty()) {
        for (const auto &t : plainLines)
            lines.push_back({{"ms", -1}, {"text", t}});
    }

    return {
        {"found", isSynced || !lines.empty() || inst},
        {"synced", isSynced},
        {"instrumental", inst && !isSynced && lines.empty()},
        {"trackName", item.value("trackName", item.value("name", std::string()))},
        {"artistName", item.value("artistName", std::string())},
        {"albumName", item.value("albumName", std::string())},
        {"durationSec", item.contains("duration") && item["duration"].is_number()
                            ? int(std::lround(item["duration"].get<double>())) : 0},
        {"source", "lrclib"},
        {"lines", std::move(lines)},
        {"plain", plain}
    };
}

class LyricsService {
public:
    explicit LyricsService(ump::IHttpClient &http) : http_(http) {
        if (const char *u = std::getenv("UMP_LRCLIB_URL"); u && *u) {
            baseUrl_ = u;
            while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
        }
    }

    std::pair<int, LyricsJson> lookup(const LyricsQuery &rawQuery) {
        const LyricsQuery q = cleanLyricsMeta(rawQuery);
        if (q.title.empty()) return {400, {{"error", "title is required"}}};

        const std::string key = lyricsFoldLower(q.artist) + "|" + lyricsFoldLower(q.title)
                                + "|" + std::to_string(q.durationSec / 5);
        const long long now = nowMs();
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = cache_.find(key);
            if (it != cache_.end() && now - it->second.atMs < it->second.ttlMs) {
                return {it->second.status, it->second.body};
            }
        }

        const std::map<std::string, std::string> headers = {
            {"User-Agent", "UmediaPlus/1.45 (https://github.com/beanbo/UmediaPlus)"},
            {"Accept", "application/json"}
        };

        bool anyNetworkOk = false;
        LyricsJson fallbackPlain;
        auto gotAnswer = [](const ump::Result<ump::HttpResponse> &r) {
            return bool(r) || r.error() == ump::SourceError::NotFound;
        };

        // 1. Exact /get when title + artist + duration are known (fastest & cleanest LRCLIB path).
        if (!q.artist.empty() && q.durationSec > 0) {
            std::string url = baseUrl_ + "/get?track_name=" + lyricsUrlEncode(q.title)
                              + "&artist_name=" + lyricsUrlEncode(q.artist)
                              + "&duration=" + std::to_string(q.durationSec);
            if (!q.album.empty()) url += "&album_name=" + lyricsUrlEncode(q.album);
            auto r = http_.get(url, headers);
            if (gotAnswer(r)) anyNetworkOk = true;
            if (r && r->status == 200) {
                const LyricsJson j = LyricsJson::parse(r->body, nullptr, false);
                if (j.is_object()) {
                    LyricsJson ans = formatLyricsAnswer(j);
                    if (ans.value("synced", false) || ans.value("instrumental", false))
                        return store(key, 200, std::move(ans), kHitTtlMs);
                    if (ans.value("found", false)) fallbackPlain = std::move(ans);
                }
            }
        }

        // 2. Structured /search (track_name + artist_name) — often finds synced lyrics even when /get has plain only.
        if (!q.artist.empty()) {
            const std::string url = baseUrl_ + "/search?track_name=" + lyricsUrlEncode(q.title)
                                    + "&artist_name=" + lyricsUrlEncode(q.artist);
            auto r = http_.get(url, headers);
            if (gotAnswer(r)) anyNetworkOk = true;
            if (r && r->status == 200) {
                const LyricsJson arr = LyricsJson::parse(r->body, nullptr, false);
                const LyricsJson pick = pickBestLyrics(arr, q);
                if (!pick.empty()) {
                    LyricsJson ans = formatLyricsAnswer(pick);
                    if (ans.value("synced", false))
                        return store(key, 200, std::move(ans), kHitTtlMs);
                    if (ans.value("found", false) && fallbackPlain.empty())
                        fallbackPlain = std::move(ans);
                }
            }
        }

        // 3. Free-text /search?q= fallback (handles playlist titles / YouTube uploader channel mismatches).
        {
            const std::string freeQ = q.artist.empty() ? q.title : (q.artist + " " + q.title);
            const std::string url = baseUrl_ + "/search?q=" + lyricsUrlEncode(freeQ);
            auto r = http_.get(url, headers);
            if (gotAnswer(r)) anyNetworkOk = true;
            if (r && r->status == 200) {
                const LyricsJson arr = LyricsJson::parse(r->body, nullptr, false);
                const LyricsJson pick = pickBestLyrics(arr, q);
                if (!pick.empty()) {
                    LyricsJson ans = formatLyricsAnswer(pick);
                    if (ans.value("synced", false))
                        return store(key, 200, std::move(ans), kHitTtlMs);
                    if (ans.value("found", false) && fallbackPlain.empty())
                        fallbackPlain = std::move(ans);
                }
            }
        }

        // 4. Title-only search when artist was a playlist/channel name that didn't match LRCLIB's artistName.
        if (fallbackPlain.empty() && !q.artist.empty() && q.title.size() >= 4 && q.durationSec > 0) {
            LyricsQuery titleOnly = q;
            titleOnly.artist.clear();
            const std::string url = baseUrl_ + "/search?track_name=" + lyricsUrlEncode(q.title);
            auto r = http_.get(url, headers);
            if (gotAnswer(r)) anyNetworkOk = true;
            if (r && r->status == 200) {
                const LyricsJson arr = LyricsJson::parse(r->body, nullptr, false);
                // Require tight duration match when ignoring artist so we don't grab a random homonym song.
                LyricsJson strictArr = LyricsJson::array();
                if (arr.is_array()) {
                    for (const auto &it : arr) {
                        if (it.is_object() && it.contains("duration") && it["duration"].is_number()
                            && std::fabs(it["duration"].get<double>() - double(q.durationSec)) <= 5.0)
                            strictArr.push_back(it);
                    }
                }
                const LyricsJson pick = pickBestLyrics(strictArr, titleOnly);
                if (!pick.empty()) {
                    LyricsJson ans = formatLyricsAnswer(pick);
                    if (ans.value("found", false))
                        return store(key, 200, std::move(ans), kHitTtlMs);
                }
            }
        }

        if (!fallbackPlain.empty())
            return store(key, 200, std::move(fallbackPlain), kHitTtlMs);

        if (!anyNetworkOk)
            return store(key, 502, {{"error", "Сервис текстов песен не ответил"}}, kErrTtlMs);

        return store(key, 200, formatLyricsAnswer(LyricsJson()), kMissTtlMs);
    }

    static constexpr long long kHitTtlMs  = 24LL * 60 * 60 * 1000;
    static constexpr long long kMissTtlMs = 6LL  * 60 * 60 * 1000;
    static constexpr long long kErrTtlMs  = 60LL * 1000;
    static constexpr size_t    kMaxCache  = 512;

private:
    struct CacheEntry {
        int status = 200;
        LyricsJson body;
        long long atMs = 0;
        long long ttlMs = 0;
    };

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::pair<int, LyricsJson> store(const std::string &key, int status, LyricsJson body, long long ttlMs) {
        std::lock_guard<std::mutex> lk(mu_);
        if (cache_.size() >= kMaxCache) {
            // Evict oldest entry.
            auto oldest = cache_.begin();
            for (auto it = cache_.begin(); it != cache_.end(); ++it)
                if (it->second.atMs < oldest->second.atMs) oldest = it;
            cache_.erase(oldest);
        }
        cache_[key] = {status, body, nowMs(), ttlMs};
        return {status, std::move(body)};
    }

    ump::IHttpClient &http_;
    std::string baseUrl_ = "https://lrclib.net/api";
    std::mutex mu_;
    std::map<std::string, CacheEntry> cache_;
};

inline void registerLyricsRoutes(httplib::Server &server, LyricsService &lyrics,
                                 std::function<void(httplib::Response &, const LyricsJson &, int)> send) {
    server.Get("/api/lyrics", [&lyrics, send](const httplib::Request &req, httplib::Response &res) {
        LyricsQuery q;
        if (req.has_param("title")) q.title = req.get_param_value("title");
        if (req.has_param("artist")) q.artist = req.get_param_value("artist");
        if (req.has_param("album")) q.album = req.get_param_value("album");
        if (req.has_param("duration")) q.durationSec = std::max(0, std::atoi(req.get_param_value("duration").c_str()));
        auto [st, body] = lyrics.lookup(q);
        send(res, body, st);
    });
}

} // namespace umpgw
