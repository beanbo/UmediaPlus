#pragma once
// WHICH COPY OF AN EPISODE A CLIENT GETS, AND WHAT THE GATEWAY FETCHES AHEAD — BY PLAYER ENGINE.
//
// Until 2026-09 the PC was a crutch for ONE player: libVLC on the television cannot play the provider's
// old XviD .avi rips cleanly (`Decoder stuck` on I/P-only rips, judder on B-frame rips — see Prepare.h),
// so the gateway re-encoded them to H.264 and handed the television `/conv` copies. The TV client is now
// getting an ExoPlayer engine that plays the raw .avi correctly, and the user decided the PC should stop
// being a transcoding crutch and become ONLY an optional cache "for more stable loading": the ORIGINAL
// file, fetched ahead of time and served over the LAN, so a CDN hiccup no longer reaches the player.
// (whats-missing #1: 1080p .mkv from the CDN lost up to 9 s of frames on stream discontinuities in 15 of
// 52 sessions — a file already on this PC has no discontinuities to lose frames on.)
//
// The client says which engine will play the answer: GET /api/streams?...&player=exo|vlc
// (client-qt/src/Streams.h). No parameter = an APK that predates the engine switch = libVLC.
//   * exo            — never a transcoded copy; the original bytes: a download the user made, else the
//                      raw cache, else the CDN. Look-ahead fetches the next episodes RAW, any container.
//   * vlc / absent   — exactly the old contract: the prepared (H.264) copy first, then the user's
//                      download; look-ahead converts upcoming .avi episodes as before. A raw-cache copy,
//                      if an ExoPlayer client caused one to exist, is still better than the CDN and is
//                      offered before it — same bytes, off the LAN, with the same local .avi probe the
//                      download branch attaches.
// Pure functions plus one tiny persisted fact (EngineTracker): unit-tested in
// tests/test_cache_policy.cpp without a gateway.
#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "AtomicFile.h"

namespace umpgw {

enum class PlayerEngine { Legacy, Vlc, Exo };

// The `player` query parameter. Anything unknown is treated like an old client (the safe side: it gets
// the copies that exist for libVLC's sake).
inline PlayerEngine parsePlayerEngine(const std::string &v) {
    std::string s;
    for (unsigned char c : v) s.push_back(static_cast<char>(std::tolower(c)));
    if (s == "exo") return PlayerEngine::Exo;
    if (s == "vlc") return PlayerEngine::Vlc;
    return PlayerEngine::Legacy;
}

inline const char *engineName(PlayerEngine e) {
    switch (e) {
    case PlayerEngine::Exo: return "exo";
    case PlayerEngine::Vlc: return "vlc";
    default:                return "legacy";
    }
}

// Lower-cased extension of a URL's PATH ("" when none) — never the query string.
inline std::string urlExt(const std::string &url) {
    std::string path = url;
    if (auto q = path.find_first_of("?#"); q != std::string::npos) path.resize(q);
    const auto dot = path.find_last_of('.');
    const auto slash = path.find_last_of('/');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
    std::string ext = path.substr(dot);
    for (auto &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

// Which sources are worth CONVERTING at all (the libVLC crutch). This whole feature exists for ONE class
// of file: the pre-2015 MPEG-4 ASP (.avi) rips the provider still carries. A modern .mkv/.mp4 release is
// already H.264/HEVC that this television decodes in hardware, so re-encoding it buys nothing, costs ~40
// minutes of CPU per episode at 1080p, and can leave a file LARGER than the source. Seen live: the
// automatic look-ahead queued a 1080p H.264 .mkv and the encoder died in the muxer after burning the
// time anyway.
inline bool worthPreparing(const std::string &url) { return urlExt(url) == ".avi"; }

// Whether the raw cache can fetch it: DownloadManager is plain-http only (httplib here has no OpenSSL).
inline bool isPlainHttp(const std::string &url) { return url.rfind("http://", 0) == 0; }

// What is on this PC for the requested episode (relative file names; empty = none).
struct LocalCopies {
    std::string prepared;   // H.264 copy made for libVLC (/conv)
    std::string download;   // the user's own offline download (/dl), the original bytes
    std::string cache;      // the raw look-ahead cache (/cache), the original bytes
};

enum class StreamPick { Prepared, Download, Cache, Upstream };

inline StreamPick pickStream(PlayerEngine e, const LocalCopies &c) {
    // At initial selection only libVLC prefers a transcode. For ExoPlayer it is a worse picture (a second
    // lossy generation) of a file it plays fine in the original — and a different file than the one the
    // credits/probe hints and the user's history were measured on.
    if (e != PlayerEngine::Exo && !c.prepared.empty()) return StreamPick::Prepared;
    if (!c.download.empty()) return StreamPick::Download;   // the user's own copy: kept, never evicted
    if (!c.cache.empty()) return StreamPick::Cache;
    return StreamPick::Upstream;
}

inline const char *pickName(StreamPick p) {
    switch (p) {
    case StreamPick::Prepared: return "prepared";
    case StreamPick::Download: return "download";
    case StreamPick::Cache:    return "cache";
    default:                   return "upstream";
    }
}

// What the look-ahead does with ONE resolved upcoming episode.
//   RawCopy   — fetch the original file into the raw cache (exo);
//   Transcode — queue an H.264 conversion (vlc / old clients, .avi only — the old rule);
//   Skip      — nothing for this episode, keep walking;
//   Stop      — end the walk (the old rule: the first non-.avi ends the libVLC look-ahead).
enum class AheadAction { Skip, Stop, Transcode, RawCopy };

inline AheadAction aheadAction(PlayerEngine e, const std::string &url, bool converterOn, bool cacheOn) {
    if (e == PlayerEngine::Exo) {
        // ANY container: the point is the LAN copy, not the codec. https cannot be fetched by this build
        // (and the client can still stream it itself) — skip that one, the next may be plain http.
        return (cacheOn && isPlainHttp(url)) ? AheadAction::RawCopy : AheadAction::Skip;
    }
    if (!converterOn) return AheadAction::Stop;
    return worthPreparing(url) ? AheadAction::Transcode : AheadAction::Stop;
}

// Is the /api/streams caller this PC itself? Loopback, or a connection to one of this machine's own
// addresses FROM that same address (a client pointed at the PC's LAN IP connects from it: remote ==
// local). That is the desktop client, and an Android emulator (adb reverse and 10.0.2.2 both arrive on
// loopback) — never the television, which is a separate box on the LAN.
inline bool isThisMachine(const std::string &remote, const std::string &local) {
    if (remote.empty()) return true;                                   // unknown caller: the weakest kind
    if (remote.rfind("127.", 0) == 0 || remote == "::1" || remote.rfind("::ffff:127.", 0) == 0) return true;
    return !local.empty() && remote == local;
}

// Which engine the BACKGROUND prefetch works for, remembered per client device across restarts.
//
// The play-time look-ahead knows its requester's engine; the «Продолжить» sweeper runs with no request at
// all and asks this instead. At first it remembered only "the last /api/streams request", so every
// client flipped it: the desktop client (vlc) or an emulator run against the live gateway (exo) decided
// what the TELEVISION's continue row got prepared — and the television is the device that resumes from
// that row. Now each device (the caller's address) keeps its own engine, and the prefetch follows the
// most recent device that is NOT this PC (the television, or a phone on the LAN); only when no such
// device was ever seen does it fall back to the most recent caller of any kind — the old behaviour.
// Persisted because the sweeper's first pass runs 45 s after a gateway start, long before anyone has
// played anything. Written when a device is new or its engine changes, and otherwise at most every
// 10 minutes per device (so "most recent" survives a restart roughly right).
class EngineTracker {
public:
    struct Device {
        std::string id;              // the caller's address ("" = unattributed: the first file format)
        PlayerEngine engine = PlayerEngine::Legacy;
        long long atMs = 0;          // its last request
        bool local = true;           // this PC (desktop client, emulator): never preferred over the LAN
        long long savedAtMs = 0;     // atMs as last written to disk
    };

    explicit EngineTracker(std::string path) : path_(std::move(path)) {
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_object()) return;
        auto num = [](const nlohmann::json &o, const char *k) {
            return o.contains(k) && o[k].is_number() ? o[k].get<long long>() : 0LL;
        };
        if (j.contains("devices") && j["devices"].is_array()) {
            for (const auto &d : j["devices"]) {
                if (!d.is_object() || !d.contains("engine") || !d["engine"].is_string()) continue;
                Device dv;
                dv.id = d.contains("device") && d["device"].is_string() ? d["device"].get<std::string>() : "";
                dv.engine = parsePlayerEngine(d["engine"].get<std::string>());
                dv.atMs = num(d, "atMs");
                dv.local = !(d.contains("local") && d["local"].is_boolean()) || d["local"].get<bool>();
                dv.savedAtMs = dv.atMs;
                devices_[dv.id] = dv;
            }
        } else if (j.contains("engine") && j["engine"].is_string()) {
            // The first format: one engine, nobody's in particular. Kept as an unattributed LOCAL record, so
            // any real caller (newer) overrides it and a LAN device always does.
            Device dv;
            dv.engine = parsePlayerEngine(j["engine"].get<std::string>());
            dv.atMs = num(j, "atMs");
            dv.savedAtMs = dv.atMs;
            devices_[dv.id] = dv;
        }
    }

    // A /api/streams request from `device` (its address; `local` = isThisMachine) to be played by `e`.
    // True when that DEVICE's engine changed, or the device is new — the caller logs the switch.
    bool seen(PlayerEngine e, long long nowMs, const std::string &device = std::string(), bool local = true) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = devices_.find(device);
        const bool fresh = it == devices_.end();
        Device &d = fresh ? devices_[device] : it->second;
        const bool changed = fresh || d.engine != e;
        const bool moved = d.local != local;
        d.id = device; d.engine = e; d.atMs = nowMs; d.local = local;
        if (fresh) trimLocked(device);
        if (changed || moved || nowMs - d.savedAtMs >= kResaveMs) {
            d.savedAtMs = nowMs;
            persistLocked();
        }
        return changed;
    }

    // The engine the background prefetch follows (the class note); Legacy when nothing was ever seen.
    PlayerEngine last() const {
        std::lock_guard<std::mutex> lk(m_);
        const Device *d = preferredLocked();
        return d ? d->engine : PlayerEngine::Legacy;
    }
    long long atMs() const {
        std::lock_guard<std::mutex> lk(m_);
        const Device *d = preferredLocked();
        return d ? d->atMs : 0;
    }
    bool known() const { std::lock_guard<std::mutex> lk(m_); return !devices_.empty(); }
    // Whose engine that is ("" = unattributed) — for the log and /api/cache.
    std::string lastDevice() const {
        std::lock_guard<std::mutex> lk(m_);
        const Device *d = preferredLocked();
        return d ? d->id : std::string();
    }

    // Every remembered device, newest first; `followed` marks the one the prefetch works for.
    nlohmann::json describe() const {
        std::lock_guard<std::mutex> lk(m_);
        const Device *pref = preferredLocked();
        std::vector<const Device *> v;
        for (const auto &kv : devices_) v.push_back(&kv.second);
        std::sort(v.begin(), v.end(), [](const Device *a, const Device *b) { return a->atMs > b->atMs; });
        nlohmann::json arr = nlohmann::json::array();
        for (const Device *d : v)
            arr.push_back(nlohmann::json{{"device", d->id}, {"engine", engineName(d->engine)}, {"atMs", d->atMs},
                                         {"local", d->local}, {"followed", d == pref}});
        return arr;
    }

private:
    static constexpr long long kResaveMs = 10LL * 60 * 1000;
    static constexpr size_t kMaxDevices = 16;   // DHCP churn must not grow the file forever

    // A LAN device beats this PC; among equals, the most recent request.
    const Device *preferredLocked() const {
        const Device *best = nullptr;
        for (const auto &kv : devices_) {
            const Device &d = kv.second;
            if (!best || (d.local != best->local ? !d.local : d.atMs > best->atMs)) best = &d;
        }
        return best;
    }

    // Drop the longest-silent devices over the cap — never the one that just asked.
    void trimLocked(const std::string &keep) {
        while (devices_.size() > kMaxDevices) {
            auto oldest = devices_.end();
            for (auto it = devices_.begin(); it != devices_.end(); ++it)
                if (it->first != keep && (oldest == devices_.end() || it->second.atMs < oldest->second.atMs))
                    oldest = it;
            if (oldest == devices_.end()) break;
            devices_.erase(oldest);
        }
    }

    void persistLocked() const {
        nlohmann::json devs = nlohmann::json::array();
        for (const auto &kv : devices_) {
            const Device &d = kv.second;
            devs.push_back(nlohmann::json{{"device", d.id}, {"engine", engineName(d.engine)}, {"atMs", d.atMs},
                                          {"local", d.local}});
        }
        const Device *pref = preferredLocked();
        // Top-level engine/atMs: what the prefetch follows, readable at a glance — and still the whole
        // answer for the first format's reader, should an older build be rolled back onto this file.
        ump::writeFileAtomic(path_, nlohmann::json{{"engine", engineName(pref ? pref->engine : PlayerEngine::Legacy)},
                                                   {"atMs", pref ? pref->atMs : 0LL},
                                                   {"device", pref ? pref->id : std::string()},
                                                   {"devices", devs}}.dump());
    }

    std::string path_;
    mutable std::mutex m_;
    std::map<std::string, Device> devices_;
};

}  // namespace umpgw
