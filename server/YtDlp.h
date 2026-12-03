#pragma once
// YouTube stream resolver for the YouTube Music adapter (docs/24). The native InnerTube adapter in
// core/ handles all metadata; turning a videoId into a fresh, playable audio URL is delegated here to
// yt-dlp — the maintained reference implementation of YouTube's signature/n-param/PoToken/SABR
// extraction, which Metrolist itself tracks. Kept in server/ (not core/) because it spawns a process;
// core/ stays Qt- and process-free and unit-tests inject a stub resolver instead.
//
// Invocation: a standalone yt-dlp[.exe] when UMP_YTDLP points at one, otherwise `<python> -m yt_dlp`
// using a warm worker when one is free. A configured home route runs yt-dlp through a Python wrapper.
// Googlevideo binds links to the resolver's public IP, so it must match the player's egress. Default
// invocations set `--proxy ""` to ignore inherited HTTP proxy settings. InnerTube metadata has its own
// route (UMP_YTMUSIC_PROXY, CurlHttpClient) and does not bind playback links.
//
// WHY A GUARD AROUND IT (16.10.2026). Every yt-dlp run is a visit to YouTube's player API, and ~50 of
// them in ~40 minutes of player tests got the home IP the «Sign in to confirm you're not a bot» answer —
// from then on every play failed with a bare "network" 503, and each new attempt went to YouTube again.
// YtDlpResolver below keeps the run count down and stops asking while YouTube says no:
//   * a resolved link is reused until shortly before it expires (googlevideo links live ~6 h), so
//     re-opening a track or the player's prefetch of the next one does not run yt-dlp again;
//   * two requests for the same track at once share one run;
//   * the bot check (and HTTP 429 / "try again later") is recognised, and no yt-dlp runs at all for a
//     cooldown (20 min, doubling while YouTube keeps saying no, up to 2 h); the client gets a retryable
//     503 with a Russian message instead of "network";
//   * at most N runs an hour (40) — a runaway client loop must not be what flags the IP.
// The links are kept on disk too (persistPath, 03.11.2026): a gateway restart — an update, a crash, the
// launcher's watchdog — no longer forgets them, so the tracks played before it replay at once instead of each
// costing a run (and a request to YouTube) again.
#include "AtomicFile.h"
#include "Subprocess.h"
#include "YtDlpWorker.h"
#include "ports/SourceAdapter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sstream>
#include <vector>

namespace umpgw {

// ---- one yt-dlp run --------------------------------------------------------------------------------

// How to start yt-dlp. pythonExe is filled once the interpreter is probed (main.cpp); ytdlpExe, when
// set, is used directly instead. The rest are optional extras from the gateway's environment:
//   cookiesFile   → --cookies <file>       (UMP_YTDLP_COOKIES: a signed-in session; see docs/24)
//   jsRuntimes    → --js-runtimes <value>  (UMP_YTDLP_JS_RUNTIMES, e.g. "node": signed-in clients need one)
//   extractorArgs → --extractor-args <v>  (UMP_YTDLP_EXTRACTOR_ARGS, e.g. "youtube:player_client=tv")
struct YtDlpConfig {
    std::string pythonExe;
    std::string ytdlpExe;
    std::string cookiesFile;
    std::string jsRuntimes;
    std::string extractorArgs;
    long long stallMs = 30000;   // the child is killed after this long without output (= the timeout)
    std::string pythonScript;    // optional wrapper with the same argv and output as `python -m yt_dlp`
};

// A music video («Трой, включи клип …», docs/24 «Клип»): the resolver key is "clip:<videoId>"
// (YouTubeMusicAdapter::clipStreamRef) — the picture with its sound, cached apart from the same
// video's audio, which a song resolves under the bare videoId.
inline bool isClipKey(const std::string &key) { return key.rfind("clip:", 0) == 0; }

// The command line for one resolve. False when no resolver is configured at all.
inline bool ytDlpCommand(const YtDlpConfig &cfg, const std::string &key, std::string &exe,
                         std::vector<std::string> &args) {
    const bool clip = isClipKey(key);
    const std::string videoId = clip ? key.substr(5) : key;
    args.clear();
    if (!cfg.ytdlpExe.empty()) {
        exe = cfg.ytdlpExe;
    } else if (!cfg.pythonExe.empty()) {
        exe = cfg.pythonExe;
        if (cfg.pythonScript.empty()) args = {"-m", "yt_dlp"};
        else args = {cfg.pythonScript};
    } else {
        return false;
    }
    // -j: print the resolved info as a single JSON line, no download. bestaudio preferred; fall back to
    // best. --no-playlist so a watch?v=…&list=… URL doesn't expand into a whole mix. Errors still reach
    // stderr as "ERROR: …" lines under -q --no-warnings — that is what classifyYtDlpError reads.
    // A clip asks for yt-dlp's own default: its pick is not used (pickClipFormats reads the whole
    // format list of the same answer), the selector only must never be "not available".
    for (const char *a : {"-q", "--no-warnings", "--no-playlist", "-f",
                          clip ? "bv*+ba/b" : "bestaudio[acodec!=none]/bestaudio/best", "-j"})
        args.emplace_back(a);
    // Ignore the shell proxy. A home-route wrapper substitutes its own private proxy.
    args.emplace_back("--proxy");
    args.emplace_back("");
    if (!cfg.cookiesFile.empty())   { args.emplace_back("--cookies");        args.push_back(cfg.cookiesFile); }
    if (!cfg.jsRuntimes.empty())    { args.emplace_back("--js-runtimes");    args.push_back(cfg.jsRuntimes); }
    if (!cfg.extractorArgs.empty()) { args.emplace_back("--extractor-args"); args.push_back(cfg.extractorArgs); }
    args.push_back((clip ? "https://www.youtube.com/watch?v=" : "https://music.youtube.com/watch?v=") + videoId);
    return true;
}

// What one run came to.
enum class YtDlpOutcome {
    Ok,           // a playable audio URL
    BotCheck,     // «Sign in to confirm you're not a bot» / a captcha: YouTube flagged this IP
    Throttled,    // HTTP 429, or "This content isn't available, try again later" (session rate limit)
    Unavailable,  // removed / private / no such video — final
    Restricted,   // age, region or Premium gate — final for this IP/account
    NoStream,     // extracted, but no URL for the chosen format (SABR-only and the like)
    Stalled,      // the child said nothing for stallMs and was killed
    NotStarted,   // the interpreter / binary could not be started
    Failed,       // anything else: network, extractor breakage, unreadable output
};

inline const char *ytDlpOutcomeName(YtDlpOutcome o) {
    switch (o) {
        case YtDlpOutcome::Ok:          return "ok";
        case YtDlpOutcome::BotCheck:    return "bot_check";
        case YtDlpOutcome::Throttled:   return "too_many_requests";
        case YtDlpOutcome::Unavailable: return "unavailable";
        case YtDlpOutcome::Restricted:  return "restricted";
        case YtDlpOutcome::NoStream:    return "no_stream";
        case YtDlpOutcome::Stalled:     return "stalled";
        case YtDlpOutcome::NotStarted:  return "not_started";
        case YtDlpOutcome::Failed:      return "failed";
    }
    return "failed";
}

// The SourceError a failed run maps to (doResolve turns it into the HTTP status). The bot check is
// RateLimited — retryable, "the source asked us to back off" — never Blocked: a 403 reads as "this
// track is gone or banned in your region" to the client, and it will be back within hours.
inline ump::SourceError ytDlpSourceError(YtDlpOutcome o) {
    switch (o) {
        case YtDlpOutcome::BotCheck:
        case YtDlpOutcome::Throttled:
        case YtDlpOutcome::Stalled:     return ump::SourceError::RateLimited;
        case YtDlpOutcome::Unavailable: return ump::SourceError::NotFound;
        case YtDlpOutcome::Restricted:  return ump::SourceError::Blocked;
        case YtDlpOutcome::NoStream:    return ump::SourceError::Expired;
        default:                        return ump::SourceError::Network;
    }
}

// Sort yt-dlp's error text into an outcome. The text is YouTube's own playability reason that yt-dlp
// passes through (English: yt-dlp asks with hl=en), so match on stable fragments, case-blind. ASCII
// fragments only: YouTube writes "you’re" with U+2019, which reaches us as UTF-8 or, through a cp1251
// console pipe, as byte 0x92 — "not a bot" is the same either way.
inline YtDlpOutcome classifyYtDlpError(const std::string &text) {
    std::string t;
    t.reserve(text.size());
    for (char c : text) t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto has = [&](const char *s) { return t.find(s) != std::string::npos; };
    if (has("not a bot") || has("captcha")) return YtDlpOutcome::BotCheck;
    if (has("http error 429") || has("too many requests") || has("try again later") || has("rate-limited")
        || has("rate limited"))
        return YtDlpOutcome::Throttled;
    // Before "not available": "Requested format is not available" is about formats, not the video.
    if (has("requested format is not available") || has("only images are available")) return YtDlpOutcome::NoStream;
    if (has("confirm your age") || has("age-restricted") || has("inappropriate") || has("your country")
        || has("geo restrict") || has("geo-restrict") || has("from your location") || has("premium")
        || has("members-only") || has("join this channel"))
        return YtDlpOutcome::Restricted;
    if (has("video unavailable") || has("this video is unavailable") || has("is not available")
        || has("private video") || has("has been removed") || has("no longer available")
        || has("does not exist") || has("account associated with this video has been terminated")
        || has("incomplete youtube id"))
        return YtDlpOutcome::Unavailable;
    return YtDlpOutcome::Failed;
}

// yt-dlp's error text made safe for JSON: valid UTF-8 kept, any other byte replaced ('?', or "'" for the
// cp1251 quotes 0x91/0x92 that "you’re" turns into through a cp1251 pipe). The message lands in
// /api/health, and json::dump() throws on invalid UTF-8 — the health endpoint the Projects-control
// agent polls must not fail because of how a Python console encoded an apostrophe.
inline std::string utf8OrReplaced(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        bool ok = len > 0 && i + len <= s.size();
        for (std::size_t k = 1; ok && k < len; ++k) ok = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
        if (ok && len > 1) {   // no overlong forms, no surrogates, nothing past U+10FFFF (RFC 3629)
            const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            if ((len == 2 && c < 0xC2) || (len == 3 && c == 0xE0 && c1 < 0xA0) || (len == 3 && c == 0xED && c1 >= 0xA0)
                || (len == 4 && ((c == 0xF0 && c1 < 0x90) || c > 0xF4 || (c == 0xF4 && c1 >= 0x90))))
                ok = false;
        }
        if (ok) {
            out.append(s, i, len);
            i += len;
        } else {
            out += (c == 0x91 || c == 0x92) ? '\'' : '?';
            ++i;
        }
    }
    return out;
}

// The value of one query parameter (?name=… or &name=…), "" when absent. Exact names only: a
// googlevideo URL also carries `sparams=expire%2Cei%2Cip…`, where a plain find("expire=") would land.
inline std::string urlQueryParam(const std::string &url, const std::string &name) {
    const auto q = url.find('?');
    if (q == std::string::npos) return {};
    for (std::size_t p = q; p != std::string::npos && p < url.size(); p = url.find('&', p + 1)) {
        if (url.compare(p + 1, name.size(), name) == 0 && p + 1 + name.size() < url.size()
            && url[p + 1 + name.size()] == '=') {
            const std::size_t v = p + 2 + name.size();
            const std::size_t end = url.find('&', v);
            return url.substr(v, end == std::string::npos ? std::string::npos : end - v);
        }
    }
    return {};
}

struct YtDlpRun {
    YtDlpOutcome outcome = YtDlpOutcome::Failed;
    ump::ResolvedStream stream;   // Ok only
    double durationSec = 0;       // Ok only; 0 = yt-dlp did not say
    std::string ip;               // Ok only: the link's ip= (the address that resolved it)
    std::string message;          // the ERROR text (or the last line) when not Ok — for the log
};

// A clip's links out of yt-dlp's whole format list (`formats` of the -j answer). YouTube serves 720p and
// up only as picture-only files plus separate sound; one file with both is 360p at best (format 18). So:
//   url           — the best H.264 (avc1) picture up to 1080p: what every TV decodes in hardware, ExoPlayer
//                   and libVLC both open as a plain mp4 (no DASH manifest; the APK has no DASH module);
//   videoVariants — every SDR picture-only file in H.264, VP9 or AV1 (the best of each codec, height and
//                   frame rate): /api/streams hands a client a taller one when it says it decodes it
//                   (pickVideoVariant, docs/25 «4K» — 1440p/2160p exist in VP9 and AV1 only);
//   audioUrl      — the sound: RUSSIAN when the video has a Russian track (YouTube's dubs, auto or not:
//                   docs/25 «Озвучка»), else the original, else whatever there is; AAC (m4a) before opus,
//                   then the higher bitrate; audioLang says which language it is;
//   fallbackUrl   — the best single file with both, for a player that cannot add a track.
// Without a picture/sound pair the single file is `url` itself (audioUrl empty). Plain https only: an
// HLS/DASH manifest URL would need a module the APK lacks. Pure (unit-tested).
inline std::string clipCodecFamily(const std::string &vcodec) {
    if (vcodec.rfind("avc1", 0) == 0) return "avc1";
    if (vcodec == "vp9" || vcodec.rfind("vp09.00.", 0) == 0) return "vp9";   // profile 0 = 8-bit SDR
    if (vcodec.rfind("av01.", 0) == 0) {                                       // av01.<profile>.<level>.<depth>
        const std::size_t last = vcodec.rfind('.');
        const std::string depth = last == std::string::npos ? std::string() : vcodec.substr(last + 1);
        return (depth == "08" || depth.size() != 2) ? "av01" : std::string();   // 10-bit = HDR here
    }
    return {};
}

inline bool pickClipFormats(const nlohmann::json &info, YtDlpRun &r) {
    if (!info.contains("formats") || !info["formats"].is_array()) return false;
    auto strOf = [](const nlohmann::json &o, const char *k) -> std::string {
        return (o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : std::string();
    };
    auto numOf = [](const nlohmann::json &o, const char *k) -> double {
        return (o.contains(k) && o[k].is_number()) ? o[k].get<double>() : 0.0;
    };
    auto lower = [](std::string v) {
        for (char &c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return v;
    };
    // The sound's place in the order: Russian (3), the original (2: "original" in the note, or yt-dlp's
    // language_preference for it), one with no language at all — a video with a single track (1), others (0).
    auto audioRank = [&](const nlohmann::json &f) {
        const std::string lang = lower(strOf(f, "language"));
        if (lang == "ru" || lang.rfind("ru-", 0) == 0) return 3;
        if (lower(strOf(f, "format_note")).find("original") != std::string::npos || numOf(f, "language_preference") >= 10)
            return 2;
        return lang.empty() ? 1 : 0;
    };
    const nlohmann::json *video = nullptr, *audio = nullptr, *muxed = nullptr;
    bool audioIsAac = false;
    int audioBest = -1;
    // Higher is better: height first, then bitrate.
    auto better = [&](const nlohmann::json &a, const nlohmann::json *b) {
        if (!b) return true;
        if (numOf(a, "height") != numOf(*b, "height")) return numOf(a, "height") > numOf(*b, "height");
        return numOf(a, "tbr") > numOf(*b, "tbr");
    };
    std::map<std::string, ump::ResolvedStream::VideoVariant> variants;   // codec|height|fps -> the best
    for (const auto &f : info["formats"]) {
        if (!f.is_object() || strOf(f, "url").empty() || strOf(f, "protocol") != "https") continue;
        const std::string vc = strOf(f, "vcodec"), ac = strOf(f, "acodec");
        const bool hasV = !vc.empty() && vc != "none", hasA = !ac.empty() && ac != "none";
        const double h = numOf(f, "height");
        if (hasV && hasA) {
            if (h <= 1080 && better(f, muxed)) muxed = &f;
        } else if (hasV) {
            if (vc.rfind("avc1", 0) == 0 && h > 0 && h <= 1080 && better(f, video)) video = &f;
            const std::string family = clipCodecFamily(vc);
            const std::string range = strOf(f, "dynamic_range");
            if (!family.empty() && h > 0 && h <= 2160 && (range.empty() || range == "SDR")) {
                const int fps = static_cast<int>(numOf(f, "fps") + 0.5);
                const std::string key = family + "|" + std::to_string(static_cast<int>(h)) + "|" + std::to_string(fps);
                auto it = variants.find(key);
                if (it == variants.end() || numOf(f, "tbr") > it->second.tbrKbps)
                    variants[key] = ump::ResolvedStream::VideoVariant{strOf(f, "url"), family, static_cast<int>(h), fps, numOf(f, "tbr")};
            }
        } else if (hasA) {
            const bool aac = ac.rfind("mp4a", 0) == 0;
            const int rank = audioRank(f);
            if (!audio || rank > audioBest ||
                (rank == audioBest && ((aac && !audioIsAac) || (aac == audioIsAac && numOf(f, "tbr") > numOf(*audio, "tbr"))))) {
                audio = &f;
                audioIsAac = aac;
                audioBest = rank;
            }
        }
    }
    const nlohmann::json *main = (video && audio) ? video : muxed;
    if (!main) return false;
    r.stream.url = strOf(*main, "url");
    if (main == video) {
        r.stream.audioUrl = strOf(*audio, "url");
        r.stream.audioLang = strOf(*audio, "language");
        if (muxed) r.stream.fallbackUrl = strOf(*muxed, "url");
        for (auto &[key, v] : variants) r.stream.videoVariants.push_back(std::move(v));
        std::sort(r.stream.videoVariants.begin(), r.stream.videoVariants.end(),
                  [](const auto &a, const auto &b) { return a.height != b.height ? a.height > b.height : a.fps > b.fps; });
    }
    if (main->contains("http_headers") && (*main)["http_headers"].is_object())
        for (auto it = (*main)["http_headers"].begin(); it != (*main)["http_headers"].end(); ++it)
            if (it.value().is_string()) r.stream.headers[it.key()] = it.value().get<std::string>();
    return true;
}

// The picture for a client that says what it decodes in hardware (docs/25 «4K»; client-qt/src/VideoCaps.h):
//     vcaps = "avc1.<h30>.<h60>,vp9.<h30>.<h60>,av01.<h30>.<h60>"   — per codec the tallest picture it takes
// at 30 and at 60 frames a second (0 = none). The tallest variant the client takes wins; at one height H.264
// before VP9 before AV1 (the lighter decoder), then the higher frame rate, then the higher bitrate. nullptr:
// nothing taller than `url` fits, or no vcaps (an older client) — `url` it is.
inline const ump::ResolvedStream::VideoVariant *pickVideoVariant(const ump::ResolvedStream &s, const std::string &vcaps) {
    if (vcaps.empty() || s.videoVariants.empty()) return nullptr;
    std::map<std::string, std::pair<int, int>> caps;   // codec -> (h30, h60)
    std::stringstream all(vcaps);
    for (std::string part; std::getline(all, part, ',');) {
        std::stringstream one(part);
        std::string codec, h30, h60;
        if (!std::getline(one, codec, '.') || !std::getline(one, h30, '.') || !std::getline(one, h60, '.')) continue;
        try { caps[codec] = {std::stoi(h30), std::stoi(h60)}; } catch (...) {}
    }
    auto order = [](const std::string &c) { return c == "avc1" ? 0 : c == "vp9" ? 1 : 2; };
    const ump::ResolvedStream::VideoVariant *best = nullptr;
    for (const auto &v : s.videoVariants) {
        auto it = caps.find(v.codec);
        if (it == caps.end()) continue;
        const int limit = v.fps > 31 ? it->second.second : it->second.first;
        if (v.height > limit) continue;
        if (!best || v.height > best->height ||
            (v.height == best->height && (order(v.codec) < order(best->codec) ||
                                          (order(v.codec) == order(best->codec) &&
                                           (v.fps > best->fps || (v.fps == best->fps && v.tbrKbps > best->tbrKbps))))))
            best = &v;
    }
    return (best && best->url != s.url) ? best : nullptr;
}

// Read the captured stdout+stderr and exit code of one `yt-dlp -j` run. Pure (unit-tested). `clip`: the
// run was for a music video (isClipKey) — its links come from pickClipFormats.
inline YtDlpRun parseYtDlpOutput(const std::string &out, int rc, bool clip = false) {
    YtDlpRun r;
    std::string errors, lastLine, jsonLine;
    std::size_t pos = 0;
    while (pos < out.size()) {
        std::size_t nl = out.find('\n', pos);
        if (nl == std::string::npos) nl = out.size();
        std::string line = out.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        if (line.front() == '{') { jsonLine = line; continue; }   // -j prints exactly one such line
        if (line.rfind("ERROR:", 0) == 0) {
            std::string m = line.substr(6);
            while (!m.empty() && m.front() == ' ') m.erase(0, 1);
            if (!errors.empty()) errors += " | ";
            errors += m;
        }
        lastLine = line;
    }

    if (!jsonLine.empty()) {
        const nlohmann::json info = nlohmann::json::parse(jsonLine, nullptr, false);
        if (info.is_object()) {
            auto strOf = [](const nlohmann::json &o, const char *k) -> std::string {
                if (o.is_object() && o.contains(k) && o[k].is_string()) return o[k].get<std::string>();
                return {};
            };
            if (clip) {
                if (!pickClipFormats(info, r)) {
                    r.outcome = YtDlpOutcome::NoStream;
                    r.message = "no plain https video format";
                    return r;
                }
            } else {
                // Selected-format URL: top-level `url`, else requested_downloads[0].url.
                std::string url = strOf(info, "url");
                const nlohmann::json *hdrSrc = &info;
                if (url.empty() && info.contains("requested_downloads") && info["requested_downloads"].is_array()
                    && !info["requested_downloads"].empty()) {
                    const nlohmann::json &rd = info["requested_downloads"][0];
                    url = strOf(rd, "url");
                    hdrSrc = &rd;
                }
                if (url.empty()) {   // playable metadata but no stream (geo/age/SABR-only)
                    r.outcome = YtDlpOutcome::NoStream;
                    r.message = "no url for the selected format";
                    return r;
                }
                r.stream.url = url;
                // CDN headers yt-dlp says the URL expects (mainly User-Agent); forwarded to the player + downloader.
                if (hdrSrc->contains("http_headers") && (*hdrSrc)["http_headers"].is_object())
                    for (auto it = (*hdrSrc)["http_headers"].begin(); it != (*hdrSrc)["http_headers"].end(); ++it)
                        if (it.value().is_string()) r.stream.headers[it.key()] = it.value().get<std::string>();
            }
            r.outcome = YtDlpOutcome::Ok;
            const std::string &url = r.stream.url;
            // Expiry: googlevideo URLs carry ?expire=<epoch seconds>.
            if (const std::string ex = urlQueryParam(url, "expire"); !ex.empty())
                if (const long long sec = std::atoll(ex.c_str()); sec > 0) r.stream.expiresAtMs = sec * 1000;
            if (info.contains("duration") && info["duration"].is_number())
                r.durationSec = std::max(0.0, info["duration"].get<double>());
            r.ip = urlQueryParam(url, "ip");
            return r;
        }
    }

    if (!errors.empty()) {
        r.outcome = classifyYtDlpError(errors);
        r.message = utf8OrReplaced(errors);
    } else if (rc == -1) {
        r.outcome = YtDlpOutcome::NotStarted;
        r.message = "could not start yt-dlp";
    } else if (rc == ump::kStalledExitCode) {
        r.outcome = YtDlpOutcome::Stalled;
        r.message = "no output, killed";
    } else {
        r.outcome = jsonLine.empty() ? classifyYtDlpError(lastLine) : YtDlpOutcome::Failed;
        r.message = !lastLine.empty() ? utf8OrReplaced(lastLine) : (jsonLine.empty() ? "no output" : "unreadable JSON");
    }
    return r;
}

// Run yt-dlp once for `videoId` — a song's audio, or a "clip:" key. In a warm worker of `pool` when one is
// free (server/YtDlpWorker.h: the same argv, the same printed text, the same parser below), else as a
// process of its own, as always; `pool` nullptr = always a process. tests/test_ytdlp_worker.cpp runs both
// against a fake yt_dlp module and compares them.
inline YtDlpRun runYtDlpWith(YtDlpWorkerPool *pool, const YtDlpConfig &cfg, const std::string &videoId) {
    std::string exe;
    std::vector<std::string> args;
    if (videoId.empty() || !ytDlpCommand(cfg, videoId, exe, args)) {
        YtDlpRun r;
        r.outcome = YtDlpOutcome::NotStarted;
        r.message = videoId.empty() ? "empty video id" : "no yt-dlp configured";
        return r;
    }
    if (pool && cfg.ytdlpExe.empty() && cfg.pythonScript.empty() && args.size() > 2)
        if (auto w = pool->run(exe, std::vector<std::string>(args.begin() + 2, args.end()), cfg.stallMs))
            return parseYtDlpOutput(w->output, w->rc, isClipKey(videoId));
    std::string buf;
    const int rc = ump::runProcess(
        exe, args, [&](const std::string &line) { buf += line; buf += '\n'; },
        /*lowPriority=*/true, /*extraEnv=*/{}, /*stallMs=*/cfg.stallMs);
    return parseYtDlpOutput(buf, rc, isClipKey(videoId));
}

// The gateway's resolve (YtDlpFastRunner's default runner): the gateway-wide warm pool, else a process.
inline YtDlpRun runYtDlp(const YtDlpConfig &cfg, const std::string &videoId) {
    return runYtDlpWith(&ytDlpWorkers(), cfg, videoId);
}

// ---- the guard: cache, cooldown, hourly cap, one run per track at a time ---------------------------

struct YtDlpResolverOptions {
    long long cooldownMs = 20 * 60 * 1000LL;          // the pause after a bot check / 429…
    long long maxCooldownMs = 2 * 3600 * 1000LL;      // …doubling while YouTube keeps saying no, up to this
    int maxRunsPerHour = 40;                          // yt-dlp runs in any 60 minutes; 0 = no cap
    long long recheckWindowMs = 60 * 1000LL;          // asked again this soon after a hand-out = it failed…
    long long refreshGapMs = 10 * 60 * 1000LL;        // …but at most one such forced refresh per track per gap
    long long safetyMs = 20 * 60 * 1000LL;            // a reused link must outlive the track by this much
    long long unknownDurationMs = 60 * 60 * 1000LL;   // assumed track length when yt-dlp gave none
    std::size_t maxEntries = 512;
    std::string persistPath;                          // the links kept on disk across restarts; "" = memory only
};

// The active "no yt-dlp now" state. reason: "bot_check", "too_many_requests" (YouTube said so),
// "local_cap" (our own hourly cap), "probe" (a probe run after a cooldown is in flight); "" = none.
struct YtDlpThrottle {
    std::string reason;
    long long untilMs = 0;
};

enum class YtDlpCachePolicy { Legacy, Reuse, Refresh };

class YtDlpResolver {
public:
    using Runner = std::function<YtDlpRun(const std::string &videoId)>;
    using Clock = std::function<long long()>;                 // epoch milliseconds
    using Log = std::function<void(const std::string &)>;

    explicit YtDlpResolver(Runner run, YtDlpResolverOptions opt = YtDlpResolverOptions(),
                           Clock clock = nullptr, Log log = nullptr)
        : run_(std::move(run)), opt_(opt), clock_(std::move(clock)), log_(std::move(log)) {
        if (!clock_)
            clock_ = [] {
                return std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch()).count();
            };
        if (!log_) log_ = [](const std::string &s) { std::cout << s << std::endl; };
        loadLinks();
    }

    ump::Result<ump::ResolvedStream> resolve(const std::string &videoId,
                                           YtDlpCachePolicy policy = YtDlpCachePolicy::Legacy) {
        return resolveImpl(videoId, false, policy);
    }

    // Resolve a track AHEAD of the player: for the voice «включи …» the gateway knows the pick before the
    // TV has even polled the command (main.cpp, POST /api/remote). The link is cached like any other but
    // is NOT a hand-out — the player's real request a few seconds later is then served from the cache
    // instead of being taken for a re-ask after a link that did not play (step 1 below), which would run
    // yt-dlp a second time. A player request that joins the warm-up's run is a hand-out as usual. A track
    // cached already costs nothing; paused runs stay paused. Blocks for the run: call it off the request thread.
    ump::Result<ump::ResolvedStream> warm(const std::string &videoId) {
        return resolveImpl(videoId, true, YtDlpCachePolicy::Reuse);
    }

private:
    ump::Result<ump::ResolvedStream> resolveImpl(const std::string &videoId, bool warm, YtDlpCachePolicy policy) {
        if (videoId.empty()) return ump::SourceError::NotFound;
        std::unique_lock<std::mutex> lk(mu_);
        long long now = clock_();

        // 1. Reuse a link that is still good for this whole track. A player that knows the last link
        //    failed can explicitly request a fresh one. Older players signal that by asking again
        //    within a minute. Either way, respect the refresh gap and the shared cooldown.
        std::optional<Entry> fallback;
        if (auto it = cache_.find(videoId); it != cache_.end()) {
            Entry &en = it->second;
            if (!usable(en, now)) {
                cache_.erase(it);
            } else if (warm) {
                return en.stream;   // nothing to do ahead: the player will be served from the cache
            } else {
                const bool quickReask = now - en.servedAtMs < opt_.recheckWindowMs;
                const bool refresh = policy == YtDlpCachePolicy::Refresh ||
                                     (policy == YtDlpCachePolicy::Legacy && quickReask);
                const bool mayForce = now - en.forcedAtMs >= opt_.refreshGapMs;
                if (!refresh || !mayForce || !gateLocked(now).reason.empty()) {
                    en.servedAtMs = now;
                    ++hits_;
                    log_("ytdlp: " + videoId + " served from cache (link valid " + span(en.expiresAtMs - now)
                         + " more)");
                    return en.stream;
                }
                en.forcedAtMs = now;
                fallback = en;
                log_("ytdlp: " + videoId + (policy == YtDlpCachePolicy::Refresh
                    ? " player requested a fresh link"
                    : " asked again " + std::to_string((now - en.servedAtMs) / 1000)
                                        + " s after its link was handed out") + " - resolving a fresh one");
            }
        }

        // 2. Already being resolved (the player's prefetch and an open, the TV and the PC): share that run.
        if (auto f = inflight_.find(videoId); f != inflight_.end()) {
            std::shared_ptr<Flight> fl = f->second;
            if (!warm) fl->handedOut = true;   // the player takes this run's link (a warm-up's included)
            log_("ytdlp: " + videoId + " is being resolved already - sharing that run");
            cv_.wait(lk, [&] { return fl->done; });
            ++joined_;
            return *fl->result;
        }

        // 3. Runs paused (YouTube said no, a probe is out, or the hourly cap): answer without asking.
        if (const YtDlpThrottle g = gateLocked(now); !g.reason.empty()) {
            ++refused_;
            if (now - lastRefusalLogMs_ >= 60 * 1000LL) {
                lastRefusalLogMs_ = now;
                log_("ytdlp: " + videoId + " not resolved - yt-dlp paused (" + g.reason + ", "
                     + span(g.untilMs - now) + " left)");
            }
            return ump::SourceError::RateLimited;
        }

        // 4. Run yt-dlp, outside the lock. The first run after a cooldown is the probe: until it answers,
        //    other tracks wait their turn instead of all hitting YouTube at once.
        const bool probe = consecutiveThrottles_ > 0;
        if (probe) probing_ = true;
        runs_.push_back(now);
        ++runsTotal_;
        if (warm) ++warmRuns_;
        auto fl = std::make_shared<Flight>();
        fl->handedOut = !warm;
        inflight_[videoId] = fl;
        lk.unlock();
        const auto t0 = std::chrono::steady_clock::now();
        YtDlpRun r;
        try {
            r = run_(videoId);
        } catch (...) {
            r.outcome = YtDlpOutcome::Failed;
            r.message = "resolver threw";
        }
        const long long tookMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - t0).count();
        lk.lock();
        now = clock_();
        if (probe) probing_ = false;
        ump::Result<ump::ResolvedStream> out = settleLocked(videoId, r, now, tookMs, fallback);
        // Only a warm-up took this link: not handed out yet, so the player's first ask is no re-ask.
        if (!fl->handedOut)
            if (auto it = cache_.find(videoId); it != cache_.end()) it->second.servedAtMs = 0;
        fl->result.emplace(out);
        fl->done = true;
        inflight_.erase(videoId);
        cv_.notify_all();
        return out;
    }

public:
    // The pause in force right now (reason "" = none). doResolve reads it to tell the client why.
    YtDlpThrottle throttle() const {
        std::lock_guard<std::mutex> lk(mu_);
        return gateLocked(clock_());
    }

    // For /api/health.
    nlohmann::json describe() const {
        std::lock_guard<std::mutex> lk(mu_);
        const long long now = clock_();
        const YtDlpThrottle g = gateLocked(now);
        std::size_t live = 0;
        for (const auto &kv : cache_) if (usable(kv.second, now)) ++live;
        nlohmann::json pause = nullptr;
        if (!g.reason.empty())
            pause = {{"reason", g.reason}, {"untilMs", g.untilMs}, {"leftMs", std::max(0LL, g.untilMs - now)}};
        return {{"cached", live},
                {"hits", hits_},
                {"runs", runsTotal_},
                {"joined", joined_},
                {"warmRuns", warmRuns_},   // runs started ahead of the player (warm)
                {"refused", refused_},
                {"runsLastHour", runs_.size()},   // gateLocked above dropped the older ones
                {"maxRunsPerHour", opt_.maxRunsPerHour},
                {"pause", pause},
                {"throttlesInARow", consecutiveThrottles_},
                {"lastOkAtMs", lastOkAtMs_},
                {"lastError", lastErrorAtMs_ ? nlohmann::json{{"atMs", lastErrorAtMs_}, {"outcome", lastErrorOutcome_},
                                                              {"message", lastErrorMessage_}}
                                             : nlohmann::json(nullptr)}};
    }

    // What the client shows for a pause (Russian, user-facing; the screen title already says
    // «Источник временно недоступен»).
    static std::string throttleMessage(const YtDlpThrottle &t, long long nowMs) {
        const long long left = std::max(0LL, t.untilMs - nowMs);
        const std::string in = std::to_string(std::max(1LL, (left + 59999) / 60000)) + " мин";
        if (t.reason == "bot_check")
            return "YouTube временно ограничил доступ с этого адреса (проверка «я не робот»). Повторите через " + in;
        if (t.reason == "too_many_requests")
            return "YouTube просит реже обращаться к нему (слишком много запросов). Повторите через " + in;
        if (t.reason == "local_cap")
            return "Слишком много новых треков за час — пауза, чтобы YouTube не заблокировал адрес. Повторите через " + in;
        if (t.reason == "probe")
            return "Проверяем, снял ли YouTube ограничение. Повторите через минуту";
        return "Источник временно недоступен";
    }

private:
    struct Entry {
        ump::ResolvedStream stream;
        long long expiresAtMs = 0;
        long long needMs = 0;       // the track's length + safety: how long a reused link must still live
        long long servedAtMs = 0;   // last hand-out, fresh or reused
        long long forcedAtMs = 0;   // last refresh forced by a quick re-ask
        std::string ip;             // the link's ip=
    };
    struct Flight {
        bool done = false;
        bool handedOut = false;   // a player request runs or shares it (false: only a warm-up)
        std::optional<ump::Result<ump::ResolvedStream>> result;
    };

    static bool usable(const Entry &en, long long now) {
        return en.expiresAtMs > 0 && now + en.needMs < en.expiresAtMs;
    }

    static std::string span(long long ms) {
        if (ms < 60000) return std::to_string(std::max(0LL, ms) / 1000) + " s";
        const long long m = ms / 60000;
        if (m < 60) return std::to_string(m) + " min";
        return std::to_string(m / 60) + " h " + std::to_string(m % 60) + " min";
    }

    YtDlpThrottle gateLocked(long long now) const {
        while (!runs_.empty() && now - runs_.front() >= 3600 * 1000LL) runs_.pop_front();
        if (now < pauseUntilMs_) return {pauseReason_, pauseUntilMs_};
        if (probing_) return {"probe", now + 60 * 1000LL};
        if (opt_.maxRunsPerHour > 0 && static_cast<long long>(runs_.size()) >= opt_.maxRunsPerHour)
            return {"local_cap", runs_.front() + 3600 * 1000LL};
        return {};
    }

    ump::Result<ump::ResolvedStream> settleLocked(const std::string &videoId, const YtDlpRun &r, long long now,
                                                  long long tookMs, std::optional<Entry> &fallback) {
        if (r.outcome == YtDlpOutcome::Ok) {
            const bool recovered = consecutiveThrottles_ > 0;
            consecutiveThrottles_ = 0;
            pauseUntilMs_ = 0;
            pauseReason_.clear();
            lastOkAtMs_ = now;
            // A link carries the IP that resolved it. A different one now means the home address
            // changed, and every link resolved before is refused by the CDN from the new one.
            if (!r.ip.empty()) {
                if (!lastIp_.empty() && r.ip != lastIp_) {
                    std::size_t dropped = 0;
                    for (auto it = cache_.begin(); it != cache_.end();)
                        if (!it->second.ip.empty() && it->second.ip != r.ip) { it = cache_.erase(it); ++dropped; }
                        else ++it;
                    log_("ytdlp: the resolving IP changed - dropped " + std::to_string(dropped) + " cached link(s)");
                    if (dropped) persistLocked(now);
                }
                lastIp_ = r.ip;
            }
            Entry en;
            en.stream = r.stream;
            en.expiresAtMs = r.stream.expiresAtMs.value_or(0);
            en.needMs = (r.durationSec > 0 ? static_cast<long long>(r.durationSec * 1000) : opt_.unknownDurationMs)
                      + opt_.safetyMs;
            en.servedAtMs = now;
            en.forcedAtMs = fallback ? fallback->forcedAtMs : 0;
            en.ip = r.ip;
            if (usable(en, now)) {
                cache_[videoId] = en;
                trimLocked(now);
            } else {
                cache_.erase(videoId);   // no expiry (or too short to reuse): hand out once, keep nothing
            }
            persistLocked(now);
            log_("ytdlp: " + videoId + " resolved in " + std::to_string(tookMs) + " ms"
                 + (en.expiresAtMs > 0 ? " (link valid " + span(en.expiresAtMs - now) + ")" : std::string())
                 + (recovered ? " - YouTube answers again, pause lifted" : ""));
            return r.stream;
        }

        lastErrorAtMs_ = now;
        lastErrorOutcome_ = ytDlpOutcomeName(r.outcome);
        lastErrorMessage_ = utf8OrReplaced(r.message);   // a runner other than parseYtDlpOutput may not have
        if (lastErrorMessage_.size() > 300) {           // cut on a character boundary, or dump() throws
            std::size_t cut = 300;
            while (cut > 0 && (static_cast<unsigned char>(lastErrorMessage_[cut]) & 0xC0) == 0x80) --cut;
            lastErrorMessage_ = lastErrorMessage_.substr(0, cut) + "…";
        }
        if (r.outcome == YtDlpOutcome::BotCheck || r.outcome == YtDlpOutcome::Throttled) {
            ++consecutiveThrottles_;
            long long pause = opt_.cooldownMs;
            for (int i = 1; i < consecutiveThrottles_ && pause < opt_.maxCooldownMs; ++i) pause *= 2;
            pause = std::min(pause, std::max(opt_.cooldownMs, opt_.maxCooldownMs));
            pauseUntilMs_ = now + pause;
            pauseReason_ = ytDlpOutcomeName(r.outcome);
            log_("ytdlp: " + videoId + ": YouTube " + (r.outcome == YtDlpOutcome::BotCheck ? "bot check" : "rate limit")
                 + " (" + lastErrorMessage_ + ") - no yt-dlp runs for " + span(pause) + " (" +
                 std::to_string(consecutiveThrottles_) + " in a row)");
        } else {
            log_("ytdlp: " + videoId + " failed after " + std::to_string(tookMs) + " ms: " + lastErrorOutcome_
                 + (lastErrorMessage_.empty() ? std::string() : " | " + lastErrorMessage_));
        }
        // A forced refresh that failed on something passing: the old link is still the best answer.
        const ump::SourceError err = ytDlpSourceError(r.outcome);
        if (fallback && err != ump::SourceError::NotFound && err != ump::SourceError::Blocked) {
            if (auto it = cache_.find(videoId); it != cache_.end()) it->second.servedAtMs = now;
            log_("ytdlp: " + videoId + " - keeping the cached link");
            return fallback->stream;
        }
        if (err == ump::SourceError::NotFound || err == ump::SourceError::Blocked)
            if (cache_.erase(videoId)) persistLocked(now);
        return err;
    }

    // ---- the links on disk -------------------------------------------------------------------------------
    // {"v":1,"links":{"<key>":{stream…, "expiresAtMs", "needMs", "ip"}}}: what reuse needs, nothing about
    // hand-outs — a link read back has not been handed out by THIS process, so the player's first ask is
    // never taken for a re-ask after a failed one. Written whole (writeFileAtomic) after each run that
    // changed the set: at most maxRunsPerHour writes an hour.
    static nlohmann::json streamJson(const ump::ResolvedStream &st) {
        nlohmann::json j{{"url", st.url}, {"headers", st.headers}};
        if (st.expiresAtMs) j["expiresAtMs"] = *st.expiresAtMs;
        if (!st.audioUrl.empty()) j["audioUrl"] = st.audioUrl;
        if (!st.fallbackUrl.empty()) j["fallbackUrl"] = st.fallbackUrl;
        if (!st.audioLang.empty()) j["audioLang"] = st.audioLang;
        if (!st.videoVariants.empty()) {
            nlohmann::json vv = nlohmann::json::array();
            for (const auto &v : st.videoVariants)
                vv.push_back({{"url", v.url}, {"codec", v.codec}, {"height", v.height}, {"fps", v.fps}, {"tbrKbps", v.tbrKbps}});
            j["videoVariants"] = std::move(vv);
        }
        return j;
    }
    static ump::ResolvedStream streamFrom(const nlohmann::json &j) {
        ump::ResolvedStream st;
        st.url = j.value("url", std::string());
        if (auto h = j.find("headers"); h != j.end() && h->is_object())
            for (const auto &[k, v] : h->items())
                if (v.is_string()) st.headers[k] = v.get<std::string>();
        if (auto e = j.find("expiresAtMs"); e != j.end() && e->is_number_integer()) st.expiresAtMs = e->get<long long>();
        st.audioUrl = j.value("audioUrl", std::string());
        st.fallbackUrl = j.value("fallbackUrl", std::string());
        st.audioLang = j.value("audioLang", std::string());
        if (auto vv = j.find("videoVariants"); vv != j.end() && vv->is_array())
            for (const auto &v : *vv)
                if (v.is_object())
                    st.videoVariants.push_back({v.value("url", std::string()), v.value("codec", std::string()),
                                                v.value("height", 0), v.value("fps", 0), v.value("tbrKbps", 0.0)});
        return st;
    }
    void persistLocked(long long now) {
        if (opt_.persistPath.empty()) return;
        nlohmann::json links = nlohmann::json::object();
        for (const auto &[key, en] : cache_) {
            if (!usable(en, now)) continue;
            nlohmann::json j = streamJson(en.stream);
            j["needMs"] = en.needMs;
            j["linkExpiresAtMs"] = en.expiresAtMs;
            if (!en.ip.empty()) j["ip"] = en.ip;
            links[key] = std::move(j);
        }
        std::string text;
        try {
            text = nlohmann::json{{"v", 1}, {"links", std::move(links)}}.dump();
        } catch (const std::exception &) {
            return;   // not UTF-8 somewhere: the links stay in memory only, as they used to
        }
        if (!ump::writeFileAtomic(opt_.persistPath, text)) log_("ytdlp: could not write " + opt_.persistPath);
    }
    void loadLinks() {
        if (opt_.persistPath.empty()) return;
        std::ifstream f(opt_.persistPath, std::ios::binary);
        if (!f) return;
        const nlohmann::json root = nlohmann::json::parse(f, nullptr, false);
        f.close();
        if (!root.is_object() || root.value("v", 0) != 1) return;
        const auto links = root.find("links");
        if (links == root.end() || !links->is_object()) return;
        const long long now = clock_();
        long long newest = 0;
        std::size_t kept = 0;
        for (const auto &[key, j] : links->items()) {
            if (key.empty() || !j.is_object()) continue;
            Entry en;
            try {
                en.stream = streamFrom(j);
                en.expiresAtMs = j.value("linkExpiresAtMs", 0LL);
                en.needMs = j.value("needMs", 0LL);
                en.ip = j.value("ip", std::string());
            } catch (const std::exception &) {
                continue;
            }
            if (en.stream.url.empty() || !usable(en, now)) continue;
            // The IP of the newest link: a fresh run from another one then drops the links bound to this.
            if (!en.ip.empty() && en.expiresAtMs > newest) { newest = en.expiresAtMs; lastIp_ = en.ip; }
            cache_[key] = std::move(en);
            ++kept;
        }
        trimLocked(now);
        if (kept) log_("ytdlp: " + std::to_string(kept) + " link(s) still valid, read back from " + opt_.persistPath);
    }

    void trimLocked(long long now) {
        if (cache_.size() <= opt_.maxEntries) return;
        for (auto it = cache_.begin(); it != cache_.end();)
            if (!usable(it->second, now)) it = cache_.erase(it);
            else ++it;
        while (cache_.size() > opt_.maxEntries) {
            auto oldest = cache_.begin();
            for (auto it = cache_.begin(); it != cache_.end(); ++it)
                if (it->second.servedAtMs < oldest->second.servedAtMs) oldest = it;
            cache_.erase(oldest);
        }
    }

    Runner run_;
    YtDlpResolverOptions opt_;
    Clock clock_;
    Log log_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::map<std::string, Entry> cache_;
    std::map<std::string, std::shared_ptr<Flight>> inflight_;
    mutable std::deque<long long> runs_;   // start times of recent runs (pruned by gateLocked)
    long long pauseUntilMs_ = 0;
    std::string pauseReason_;
    int consecutiveThrottles_ = 0;
    bool probing_ = false;
    std::string lastIp_;
    long long lastOkAtMs_ = 0, lastErrorAtMs_ = 0, lastRefusalLogMs_ = 0;
    std::string lastErrorOutcome_, lastErrorMessage_;
    long long hits_ = 0, runsTotal_ = 0, joined_ = 0, refused_ = 0, warmRuns_ = 0;
};

} // namespace umpgw
